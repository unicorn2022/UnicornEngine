#include "MegaLightsPass.h"
#include "DynamicRHI.h"
#include "ShaderCompiler.h"
#include "GPUScene.h"

namespace
{
    struct FMegaLightsTracePC
    {
        uint32 UniformBufIdx;
        uint32 GBufferAIdx;
        uint32 GBufferBIdx;
        uint32 DepthIdx;
        uint32 NearestSamplerIdx;
        uint32 OutReservoirBufIdx;
        uint32 OutStochasticLitUavIdx;
        uint32 Pad0;
    };

    struct FMegaLightsResolvePC
    {
        uint32 UniformBufIdx;
        uint32 GBufferAIdx;
        uint32 GBufferBIdx;
        uint32 GBufferCIdx;
        uint32 DepthIdx;
        uint32 MotionVecIdx;
        uint32 RawStochasticTexIdx;
        uint32 PrevHistoryTexIdx;
        uint32 NearestSamplerIdx;
        uint32 OutHistoryUavIdx;
        uint32 OutSceneHDRUavIdx;
        uint32 bHasHistory;
        uint32 CurrReservoirBufIdx;
        uint32 PrevReservoirBufIdx;
        uint32 PrevDepthNormTexIdx;
        uint32 OutDepthNormUavIdx;
        uint32 LinearSamplerIdx;
        uint32 Pad0;
        uint32 Pad1;
        uint32 Pad2;
    };
    static_assert(sizeof(FMegaLightsResolvePC) == 80, "FMegaLightsResolvePC must be 80 bytes");
}

FMegaLightsPass::FMegaLightsPass()
{
    Desc.TypeName = "MegaLightsPass";
    Desc.StageId = "DeferredLighting";
    Desc.DisplayName = LOCTEXT("Pass_MegaLights", "直接光照: UE5.9 MegaLights (随机直接光 RIS + 光追软阴影降噪)");
    Desc.Category = LOCTEXT("Cat_Lighting", "光照与阴影");
    Desc.BriefDescription = LOCTEXT("Pass_MegaLights_Brief",
        "UE5.9 MegaLights 随机直接光照管线，对海量阴影局部光与面光源执行目标 BRDF 加权蓄水池重要性采样 (RIS)、单光线硬件光追软阴影及时空方差钳制降噪。");
    Desc.Inputs = {
        { "GBuffer_AlbedoMetallic",  LOCTEXT("Pin_GBA", "基础色/金属度"), LOCTEXT("Pin_GBA_D", "RGBA8"), EPassPinDirection::Input, EPassResourceKind::Texture2D, EPixelFormat::R8G8B8A8_UNORM },
        { "GBuffer_NormalRoughness", LOCTEXT("Pin_GBB", "法线/粗糙度"),   LOCTEXT("Pin_GBB_D", "RGBA16"), EPassPinDirection::Input, EPassResourceKind::Texture2D, EPixelFormat::R16G16B16A16_UNORM },
        { "GBuffer_EmissiveAO",      LOCTEXT("Pin_GBC", "自发光/AO"),     LOCTEXT("Pin_GBC_D", "RGBA16F"), EPassPinDirection::Input, EPassResourceKind::Texture2D, EPixelFormat::R16G16B16A16_SFLOAT },
        { "SceneDepth",              LOCTEXT("Pin_Depth", "场景深度"),    LOCTEXT("Pin_Depth_D", "D32F"), EPassPinDirection::Input, EPassResourceKind::Texture2D, EPixelFormat::D32_SFLOAT },
        { "MotionVector",            LOCTEXT("Pin_MV", "运动向量"),       LOCTEXT("Pin_MV_D", "RG16F"), EPassPinDirection::Input, EPassResourceKind::Texture2D, EPixelFormat::R16G16_SFLOAT }
    };
    Desc.Outputs = {
        { "SceneColorHDR", LOCTEXT("Pin_HDR", "场景 HDR 光照"), LOCTEXT("Pin_HDR_D", "RGBA16F"), EPassPinDirection::Output, EPassResourceKind::Texture2D, EPixelFormat::R16G16B16A16_SFLOAT }
    };
}

FPassMemoryFootprint FMegaLightsPass::GetMemoryFootprint(const FIntPoint& ViewportSize) const
{
    const uint64 Pixels = static_cast<uint64>(std::max(1, ViewportSize.X)) * std::max(1, ViewportSize.Y);
    FPassMemoryFootprint FP{};
    FP.GpuPersistentBytes = Pixels * (2ull * sizeof(FMegaLightsReservoirGPU) + 2ull * 8ull + 2ull * 16ull) +
                            GMaxFramesInFlight * (sizeof(FMegaLightsUniformGPU) + MaxMegaLocalLights * sizeof(FClusterLightGPU));
    FP.GpuTransientEstBytes = Pixels * 8ull; // RawStochastic RGBA16F
    return FP;
}

void FMegaLightsPass::ResetHistoryResources()
{
    bHistoryValid[0] = false;
    bHistoryValid[1] = false;
}

bool FMegaLightsPass::Initialize(FDynamicRHI& RHI)
{
    bHardwareRayQuery = RHI.GetCapabilities().bRayQuery;
    NearestClampSampler = RHI.CreateSampler({ ESamplerFilter::Nearest, ESamplerAddressMode::ClampToEdge, 1.0f });
    LinearClampSampler  = RHI.CreateSampler({ ESamplerFilter::Linear, ESamplerAddressMode::ClampToEdge, 1.0f });
    LinearRepeatSampler = RHI.CreateSampler({ ESamplerFilter::Linear, ESamplerAddressMode::Repeat, 4.0f });

    auto& SCM = FShaderCompilerManager::Get();
    SCM.InitializeDefaultMappings();

    FShaderPermutationKey RTKey;
    RTKey.SetBool("USE_RAY_QUERY", bHardwareRayQuery);

    FShaderCompileRequest TraceReq{ "/Features/DeferredLighting/MegaLights/MegaLightsSampleAndTrace.usf", "SampleAndTraceMegaLightsCS", EShaderFrequency::Compute };
    if (bHardwareRayQuery)
    {
        TraceReq.Defines.push_back({ "UNICORN_ENABLE_RAY_QUERY", "1" });
    }
    auto TraceOut = SCM.CompilePermutation(TraceReq, RTKey);
    auto ResOut   = SCM.CompileShader({ "/Features/DeferredLighting/MegaLights/MegaLightsDenoiseAndResolve.usf", "DenoiseAndResolveMegaLightsCS", EShaderFrequency::Compute });
    if (!TraceOut.bSuccess || !ResOut.bSuccess)
    {
        return false;
    }

    SampleAndTracePSO = RHI.CreateComputePipelineState(
        RHI.CreateShader(EShaderFrequency::Compute, TraceOut.SpirvBytes, "SampleAndTraceMegaLightsCS", "MegaLights_TraceCS"),
        "MegaLights_TracePSO");
    DenoiseResolvePSO = RHI.CreateComputePipelineState(
        RHI.CreateShader(EShaderFrequency::Compute, ResOut.SpirvBytes, "DenoiseAndResolveMegaLightsCS", "MegaLights_ResolveCS"),
        "MegaLights_ResolvePSO");

    for (uint32 s = 0; s < GMaxFramesInFlight; ++s)
    {
        UniformBuffers[s] = RHI.CreateBuffer({
            sizeof(FMegaLightsUniformGPU), 16, EBufferUsageFlags::StorageBuffer | EBufferUsageFlags::CpuVisible,
            FString("MegaLights_Uniform_") + std::to_string(s)
        });
        LocalLightBuffers[s] = RHI.CreateBuffer({
            MaxMegaLocalLights * sizeof(FClusterLightGPU), sizeof(FClusterLightGPU),
            EBufferUsageFlags::StorageBuffer | EBufferUsageFlags::CpuVisible,
            FString("MegaLights_Lights_") + std::to_string(s)
        });
    }
    return SampleAndTracePSO && DenoiseResolvePSO && UniformBuffers[0] && LocalLightBuffers[0];
}

void FMegaLightsPass::Shutdown()
{
    SampleAndTracePSO.reset();
    DenoiseResolvePSO.reset();
    ReservoirBuffers[0].reset();
    ReservoirBuffers[1].reset();
    DirectHistory[0].reset();
    DirectHistory[1].reset();
    PrevDepthNormal[0].reset();
    PrevDepthNormal[1].reset();
    NearestClampSampler.reset();
    LinearClampSampler.reset();
    LinearRepeatSampler.reset();
    for (uint32 s = 0; s < GMaxFramesInFlight; ++s)
    {
        UniformBuffers[s].reset();
        LocalLightBuffers[s].reset();
    }
}

bool FMegaLightsPass::EnsureHistoryResources(FDynamicRHI& RHI, uint32 Width, uint32 Height)
{
    if (CachedSize.X == static_cast<int32>(Width) && CachedSize.Y == static_cast<int32>(Height) &&
        ReservoirBuffers[0] && ReservoirBuffers[1] && DirectHistory[0] && DirectHistory[1] &&
        PrevDepthNormal[0] && PrevDepthNormal[1])
    {
        return true;
    }
    const uint64 Pixels = static_cast<uint64>(Width) * Height;
    for (uint32 i = 0; i < 2u; ++i)
    {
        ReservoirBuffers[i] = RHI.CreateBuffer({
            Pixels * sizeof(FMegaLightsReservoirGPU), sizeof(FMegaLightsReservoirGPU),
            EBufferUsageFlags::StorageBuffer, FString("MegaLights_Reservoirs_") + std::to_string(i)
        });
        DirectHistory[i] = RHI.CreateTexture2D({
            Width, Height, 1, 1, EPixelFormat::R16G16B16A16_SFLOAT,
            ETextureUsageFlags::Storage | ETextureUsageFlags::Sampled,
            FString("MegaLights_History_") + std::to_string(i)
        }, nullptr, 0);
        PrevDepthNormal[i] = RHI.CreateTexture2D({
            Width, Height, 1, 1, EPixelFormat::R32G32B32A32_SFLOAT,
            ETextureUsageFlags::Storage | ETextureUsageFlags::Sampled,
            FString("MegaLights_DepthNorm_") + std::to_string(i)
        }, nullptr, 0);
        bHistoryValid[i] = false;
    }
    CachedSize = { static_cast<int32>(Width), static_cast<int32>(Height) };
    HistoryReadIdx = 0;
    return ReservoirBuffers[0] && ReservoirBuffers[1] && DirectHistory[0] && DirectHistory[1] &&
           PrevDepthNormal[0] && PrevDepthNormal[1];
}

FRDGTextureHandle FMegaLightsPass::AddToRDG(
    FRDGBuilder& Builder,
    const FGBufferTargets& GBuffer,
    const FScene& Scene,
    const FSceneView& View,
    uint64 FrameIndex,
    const FCascadedShadowData* ShadowData,
    const FGPUScene* GPUScene,
    bool bSuppressDiffuseIBL)
{
    const uint32 W = static_cast<uint32>(std::max(1, View.ViewportSize.X));
    const uint32 H = static_cast<uint32>(std::max(1, View.ViewportSize.Y));
    FRDGTextureHandle SceneHDR = Builder.CreateTexture(
        "SceneColorHDR",
        { W, H, 1, 1, EPixelFormat::R16G16B16A16_SFLOAT,
          ETextureUsageFlags::Storage | ETextureUsageFlags::Sampled | ETextureUsageFlags::RenderTarget,
          "SceneColorHDR" });

    if (!GDynamicRHI || !SampleAndTracePSO || !DenoiseResolvePSO || !EnsureHistoryResources(*GDynamicRHI, W, H))
    {
        return SceneHDR;
    }

    const uint32 Slot = static_cast<uint32>(FrameIndex % GMaxFramesInFlight);
    const uint32 PrevIdx = HistoryReadIdx;
    const uint32 CurrIdx = 1u - HistoryReadIdx;
    const bool bUseRT = bHardwareRayQuery && GPUScene && GPUScene->HasAccelerationStructure();

    const uint32 NumLights = static_cast<uint32>(std::min<size_t>(Scene.PointLights.size(), MaxMegaLocalLights));
    TArray<FClusterLightGPU> PackedLights(NumLights);
    for (uint32 i = 0; i < NumLights; ++i)
    {
        const auto& L = Scene.PointLights[i];
        PackedLights[i].PosRad = { L.Position.X, L.Position.Y, L.Position.Z, L.Radius };
        PackedLights[i].ColInt = { L.Color.X, L.Color.Y, L.Color.Z, L.Intensity };
        PackedLights[i].ShadowSlot = ShadowData ? ShadowData->GetPointShadowSlot(i) : -1;
    }

    FMegaLightsUniformGPU UData{};
    UData.InvViewProj.StoreFrom(View.InvViewProjMatrix);
    UData.PrevViewProj.StoreFrom(View.PrevViewProjMatrixUnjittered);
    UData.CameraPos         = { View.CameraPosition.X, View.CameraPosition.Y, View.CameraPosition.Z };
    UData.NearZ             = View.NearZ;
    const FVector LDir      = (-Scene.DirectionalLight.Direction).GetSafeNormal();
    UData.DirLightDir       = { LDir.X, LDir.Y, LDir.Z };
    UData.DirLightIntensity = Scene.DirectionalLight.bEnabled ? Scene.DirectionalLight.Intensity : 0.0f;
    UData.DirLightColor     = { Scene.DirectionalLight.Color.X, Scene.DirectionalLight.Color.Y, Scene.DirectionalLight.Color.Z };
    UData.FarZ              = View.FarZ;
    UData.ViewportW         = W;
    UData.ViewportH         = H;
    UData.FrameIndex        = static_cast<uint32>(FrameIndex);
    UData.LocalLightCount   = NumLights;
    UData.LocalLightBufIdx  = LocalLightBuffers[Slot]->GetBindlessIndex();
    UData.ShadowDataBufIdx  = (ShadowData && ShadowData->ShadowDataBuffer) ? ShadowData->ShadowDataBuffer->GetBindlessIndex() : UINT32_MAX;
    UData.bUseHardwareRayQuery     = bUseRT ? 1u : 0u;
    UData.TLASSlot                 = GPUScene ? GPUScene->GetActiveTLASSlot() : 0u;
    UData.GPUSceneRTInstInfoBufIdx = (GPUScene && GPUScene->RTInstanceInfoBuffer) ? GPUScene->RTInstanceInfoBuffer->GetBindlessIndex() : UINT32_MAX;
    UData.GPUSceneRTIndexBufIdx    = (GPUScene && GPUScene->RTIndexBuffer) ? GPUScene->RTIndexBuffer->GetBindlessIndex() : UINT32_MAX;
    UData.GPUSceneVertexBufIdx     = (GPUScene && GPUScene->VertexPoolBuffer) ? GPUScene->VertexPoolBuffer->GetBindlessIndex() : UINT32_MAX;
    UData.GPUSceneRTTriMatBufIdx   = (GPUScene && GPUScene->RTTriangleMaterialBuffer) ? GPUScene->RTTriangleMaterialBuffer->GetBindlessIndex() : UINT32_MAX;
    UData.GPUSceneMaterialBufIdx   = (GPUScene && GPUScene->MaterialBuffer) ? GPUScene->MaterialBuffer->GetBindlessIndex() : UINT32_MAX;
    FRHIBufferRef SkinRTBuf        = GPUScene ? GPUScene->GetActiveSkinnedRTBuffer() : nullptr;
    UData.SkinnedRTInstBufIdx      = (SkinRTBuf && GPUScene->GetActiveSkinnedRTCount() > 0u) ? SkinRTBuf->GetBindlessIndex() : UINT32_MAX;
    UData.SkinnedRTInstCount       = GPUScene ? GPUScene->GetActiveSkinnedRTCount() : 0u;
    UData.LinearRepeatSamplerIdx   = LinearRepeatSampler->GetBindlessIndex();
    UData.SamplesPerPixel          = 1u;
    UData.SourceRadiusCm           = SourceRadiusCm;
    UData.TemporalMaxFrames        = TemporalMaxFrames;
    UData.bSuppressDiffuseIBL      = bSuppressDiffuseIBL ? 1u : 0u;

    FRDGTextureHandle RawStochastic = Builder.CreateTexture(
        "MegaLights_RawStochastic",
        { W, H, 1, 1, EPixelFormat::R16G16B16A16_SFLOAT, ETextureUsageFlags::Storage | ETextureUsageFlags::Sampled, "MegaLights_RawStochastic" });
    FRDGBufferHandle CurrResH = Builder.RegisterExternalBuffer("MegaLights_CurrReservoirs", ReservoirBuffers[CurrIdx], ERHIAccess::UAVCompute);
    FRDGTextureHandle CurrHistH = Builder.RegisterExternalTexture(
        "MegaLights_CurrHist", DirectHistory[CurrIdx], bHistoryValid[CurrIdx] ? ERHIAccess::SRVCompute : ERHIAccess::Unknown);
    FRDGTextureHandle CurrDNH = Builder.RegisterExternalTexture(
        "MegaLights_CurrDN", PrevDepthNormal[CurrIdx], bHistoryValid[CurrIdx] ? ERHIAccess::SRVCompute : ERHIAccess::Unknown);
    Builder.QueueBufferExtraction(CurrResH, ERHIAccess::SRVCompute);
    Builder.QueueTextureExtraction(CurrHistH, ERHIAccess::SRVCompute);
    Builder.QueueTextureExtraction(CurrDNH, ERHIAccess::SRVCompute);
    const bool bCanUseHist = bHistoryValid[PrevIdx] && !View.bResetTemporalHistory;
    FRDGTextureHandle PrevHistH;
    FRDGTextureHandle PrevDNH;
    FRDGBufferHandle PrevResH;
    if (bCanUseHist)
    {
        PrevHistH = Builder.RegisterExternalTexture("MegaLights_PrevHist", DirectHistory[PrevIdx], ERHIAccess::SRVCompute);
        PrevDNH   = Builder.RegisterExternalTexture("MegaLights_PrevDN", PrevDepthNormal[PrevIdx], ERHIAccess::SRVCompute);
        PrevResH  = Builder.RegisterExternalBuffer("MegaLights_PrevReservoirs", ReservoirBuffers[PrevIdx], ERHIAccess::SRVCompute);
    }

    FRHIBufferRef UBuf = UniformBuffers[Slot];
    FRHIBufferRef LBuf = LocalLightBuffers[Slot];
    FRHIBufferRef CurrResBuf = ReservoirBuffers[CurrIdx];
    FRHIBufferRef PrevResBuf = ReservoirBuffers[PrevIdx];

    TArray<FRDGTextureUsage> TraceReads = {
        { GBuffer.GBufferA, ERHIAccess::SRVCompute },
        { GBuffer.GBufferB, ERHIAccess::SRVCompute },
        { GBuffer.SceneDepth, ERHIAccess::SRVCompute }
    };
    if (ShadowData && ShadowData->LocalShadowAtlas.IsValid())
    {
        TraceReads.push_back({ ShadowData->LocalShadowAtlas, ERHIAccess::SRVCompute });
    }

    Builder.AddPass(
        "MegaLights_SampleAndTrace",
        TraceReads,
        { { RawStochastic, ERHIAccess::UAVCompute } },
        {},
        { { CurrResH, ERHIAccess::UAVCompute } },
        [this, UBuf, LBuf, CurrResBuf, UData, PackedLights = std::move(PackedLights), GBuffer, RawStochastic, W, H](FRDGPassExecuteContext& Ctx)
        {
            auto& Cmd = Ctx.RHICmdList;
            Cmd.UpdateBuffer(UBuf, &UData, sizeof(UData));
            if (!PackedLights.empty())
            {
                Cmd.UpdateBuffer(LBuf, PackedLights.data(), PackedLights.size() * sizeof(FClusterLightGPU));
            }
            FMegaLightsTracePC TPC{};
            TPC.UniformBufIdx          = UBuf->GetBindlessIndex();
            TPC.GBufferAIdx            = Ctx.GetTexture(GBuffer.GBufferA)->GetBindlessIndex();
            TPC.GBufferBIdx            = Ctx.GetTexture(GBuffer.GBufferB)->GetBindlessIndex();
            TPC.DepthIdx               = Ctx.GetTexture(GBuffer.SceneDepth)->GetBindlessIndex();
            TPC.NearestSamplerIdx      = NearestClampSampler->GetBindlessIndex();
            TPC.OutReservoirBufIdx     = CurrResBuf->GetBindlessIndex();
            TPC.OutStochasticLitUavIdx = Ctx.GetTexture(RawStochastic)->GetBindlessUAVIndex();
            Cmd.SetComputePipeline(SampleAndTracePSO);
            Cmd.SetPushConstants(&TPC, sizeof(TPC));
            Cmd.Dispatch((W + 7u) / 8u, (H + 7u) / 8u, 1u);
        });

    TArray<FRDGTextureUsage> ResReads = {
        { GBuffer.GBufferA,   ERHIAccess::SRVCompute },
        { GBuffer.GBufferB,   ERHIAccess::SRVCompute },
        { GBuffer.GBufferC,   ERHIAccess::SRVCompute },
        { GBuffer.SceneDepth, ERHIAccess::SRVCompute },
        { RawStochastic,      ERHIAccess::SRVCompute }
    };
    TArray<FRDGBufferUsage> ResBufReads = { { CurrResH, ERHIAccess::SRVCompute } };
    if (GBuffer.MotionVector.IsValid()) ResReads.push_back({ GBuffer.MotionVector, ERHIAccess::SRVCompute });
    if (bCanUseHist)
    {
        ResReads.push_back({ PrevHistH, ERHIAccess::SRVCompute });
        ResReads.push_back({ PrevDNH,   ERHIAccess::SRVCompute });
        ResBufReads.push_back({ PrevResH, ERHIAccess::SRVCompute });
    }
    if (ShadowData && ShadowData->ShadowAtlas.IsValid())       ResReads.push_back({ ShadowData->ShadowAtlas, ERHIAccess::SRVCompute });
    if (ShadowData && ShadowData->ContactShadowMask.IsValid()) ResReads.push_back({ ShadowData->ContactShadowMask, ERHIAccess::SRVCompute });
    if (ShadowData && ShadowData->VSMPageTable.IsValid())      ResBufReads.push_back({ ShadowData->VSMPageTable, ERHIAccess::SRVCompute });
    if (ShadowData && ShadowData->VSMPhysicalPool.IsValid())   ResBufReads.push_back({ ShadowData->VSMPhysicalPool, ERHIAccess::SRVCompute });

    Builder.AddPass(
        "MegaLights_DenoiseAndResolve",
        ResReads,
        { { CurrHistH, ERHIAccess::UAVCompute }, { CurrDNH, ERHIAccess::UAVCompute }, { SceneHDR, ERHIAccess::UAVCompute } },
        ResBufReads,
        {},
        [this, UBuf, CurrResBuf, PrevResBuf, GBuffer, RawStochastic, PrevHistH, PrevDNH, CurrHistH, CurrDNH, SceneHDR, bCanUseHist, W, H](FRDGPassExecuteContext& Ctx)
        {
            auto& Cmd = Ctx.RHICmdList;
            FMegaLightsResolvePC RPC{};
            RPC.UniformBufIdx       = UBuf->GetBindlessIndex();
            RPC.GBufferAIdx         = Ctx.GetTexture(GBuffer.GBufferA)->GetBindlessIndex();
            RPC.GBufferBIdx         = Ctx.GetTexture(GBuffer.GBufferB)->GetBindlessIndex();
            RPC.GBufferCIdx         = Ctx.GetTexture(GBuffer.GBufferC)->GetBindlessIndex();
            RPC.DepthIdx            = Ctx.GetTexture(GBuffer.SceneDepth)->GetBindlessIndex();
            RPC.MotionVecIdx        = GBuffer.MotionVector.IsValid() ? Ctx.GetTexture(GBuffer.MotionVector)->GetBindlessIndex() : UINT32_MAX;
            RPC.RawStochasticTexIdx = Ctx.GetTexture(RawStochastic)->GetBindlessIndex();
            RPC.PrevHistoryTexIdx   = bCanUseHist ? Ctx.GetTexture(PrevHistH)->GetBindlessIndex() : 0u;
            RPC.NearestSamplerIdx   = NearestClampSampler->GetBindlessIndex();
            RPC.OutHistoryUavIdx    = Ctx.GetTexture(CurrHistH)->GetBindlessUAVIndex();
            RPC.OutSceneHDRUavIdx   = Ctx.GetTexture(SceneHDR)->GetBindlessUAVIndex();
            RPC.bHasHistory         = bCanUseHist ? 1u : 0u;
            RPC.CurrReservoirBufIdx = CurrResBuf->GetBindlessIndex();
            RPC.PrevReservoirBufIdx = bCanUseHist ? PrevResBuf->GetBindlessIndex() : UINT32_MAX;
            RPC.PrevDepthNormTexIdx = bCanUseHist ? Ctx.GetTexture(PrevDNH)->GetBindlessIndex() : 0u;
            RPC.OutDepthNormUavIdx  = Ctx.GetTexture(CurrDNH)->GetBindlessUAVIndex();
            RPC.LinearSamplerIdx    = LinearClampSampler->GetBindlessIndex();
            Cmd.SetComputePipeline(DenoiseResolvePSO);
            Cmd.SetPushConstants(&RPC, sizeof(RPC));
            Cmd.Dispatch((W + 7u) / 8u, (H + 7u) / 8u, 1u);
        });

    bHistoryValid[CurrIdx] = true;
    HistoryReadIdx = CurrIdx;
    return SceneHDR;
}
