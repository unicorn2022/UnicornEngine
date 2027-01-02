#include "PathTracingPass.h"
#include "DynamicRHI.h"
#include "ShaderCompiler.h"
#include "SharedGpuTypes.h"
#include <algorithm>
#include <cstring>

namespace
{
    constexpr uint32 MaxReSTIRPTDecals = 64u;

    struct FReSTIRPTInitialPC
    {
        uint32 UniformBufIdx;
        uint32 OutSurfBufIdx;
        uint32 OutResBufIdx;
        uint32 OutDepthUavIdx;
        uint32 OutAlbedoRoughUavIdx;
        uint32 OutNormalDepthUavIdx;
        uint32 OutEmissiveUavIdx;
        uint32 OutMotionVecUavIdx;
    };

    struct FReSTIRPTTemporalPC
    {
        uint32 UniformBufIdx;
        uint32 CurrSurfBufIdx;
        uint32 PrevSurfBufIdx;
        uint32 InitResBufIdx;
        uint32 PrevResBufIdx;
        uint32 OutResBufIdx;
        uint32 MotionVecIdx;
        uint32 Pad1;
    };

    struct FReSTIRPTSpatialPC
    {
        uint32 UniformBufIdx;
        uint32 CurrSurfBufIdx;
        uint32 SrcResBufIdx;
        uint32 DstResBufIdx;
    };

    struct FReSTIRPTResolvePC
    {
        uint32 UniformBufIdx;
        uint32 CurrSurfBufIdx;
        uint32 FinalResBufIdx;
        uint32 OutHDRUavIdx;
    };

    struct FReSTIRPTDepthBlitPC
    {
        uint32 DepthTexIdx;
        uint32 Width;
        uint32 Height;
        uint32 Pad;
    };
}

FReSTIRPTPass::FReSTIRPTPass()
{
    Desc.TypeName = "ReSTIRPTPass";
    Desc.StageId = "RayTracingCore";
    Desc.DisplayName = LOCTEXT("Pass_ReSTIRPT", "光追核心: ReSTIR PT (时空路径重采样)");
    Desc.Category = LOCTEXT("Cat_PathTracing", "纯光追管线");
    Desc.BriefDescription = LOCTEXT("Pass_ReSTIRPT_Brief",
        "基于 GRIS 重连移位映射 (Reconnection Shift Mapping) 与对称 Pairwise MIS 的硬件光追 ReSTIR PT：全分辨率主表面快照 + 多弹射后缀蓄水池时空复用，显著降低低 SPP 下的间接光与小面积光源方差。");
    Desc.Inputs = {
        { "GPUScene", LOCTEXT("Pin_RPT_Scene", "TLAS / GPU 场景"), LOCTEXT("Pin_RPT_Scene_D", "硬件光追加速结构与绑定无状态场景"), EPassPinDirection::Input, EPassResourceKind::Buffer, EPixelFormat::Unknown }
    };
    Desc.Outputs = {
        { "PathTracingHDR", LOCTEXT("Pin_PTHDR", "路径追踪 HDR"), LOCTEXT("Pin_PTHDR_D", "单帧线性 HDR 辐射度输出"), EPassPinDirection::Output, EPassResourceKind::Texture2D, EPixelFormat::R16G16B16A16_SFLOAT }
    };
    Desc.PrivateResources = {
        { "RPT_Surfaces[2]",  LOCTEXT("Res_RPT_Surf", "乒乓主表面缓冲"),   EPassResourceKind::Buffer, "全分辨率 64B/px ×2", 0, 128 * 1024 * 1024, true },
        { "RPT_Reservoirs",   LOCTEXT("Res_RPT_Res",  "重连路径蓄水池"),   EPassResourceKind::Buffer, "全分辨率 64B/px ×4", 0, 256 * 1024 * 1024, true }
    };
}

FPassMemoryFootprint FReSTIRPTPass::GetMemoryFootprint(const FIntPoint& ViewportSize) const
{
    const uint64 Pixels = static_cast<uint64>(std::max(1, ViewportSize.X)) * static_cast<uint64>(std::max(1, ViewportSize.Y));
    FPassMemoryFootprint FP;
    FP.GpuPersistentBytes = Pixels * (sizeof(FReSTIRPTPrimarySurfaceGPU) * 2ull + sizeof(FReSTIRPTReservoirGPU) * 4ull)
                          + sizeof(FReSTIRPTUniformGPU) * GMaxFramesInFlight
                          + MaxPTPointLights * sizeof(FDDGIPointLightGPU) * GMaxFramesInFlight;
    FP.GpuTransientEstBytes = Pixels * 12ull;
    return FP;
}

void FReSTIRPTPass::ResetHistoryResources()
{
    for (uint32 i = 0; i < 2; ++i)
    {
        SurfaceHistory[i].reset();
        ReservoirHistory[i].reset();
        bHistoryValid[i] = false;
    }
    InitReservoirBuf.reset();
    SpatialReservoirBuf.reset();
    CachedSize = { 0, 0 };
    HistoryReadIdx = 0;
    bHasPrevCamera = false;
    bHasRenderedAnyFrame = false;
}

bool FReSTIRPTPass::Initialize(FDynamicRHI& RHI)
{
    bHardwareRayQueryAvailable = RHI.GetCapabilities().bRayQuery;
    LinearRepeatSampler = RHI.CreateSampler({ ESamplerFilter::Linear, ESamplerAddressMode::Repeat, 4.0f });
    LinearClampSampler  = RHI.CreateSampler({ ESamplerFilter::Linear, ESamplerAddressMode::ClampToEdge, 1.0f });

    auto& SCM = FShaderCompilerManager::Get();
    auto LoadCS = [&](const char* Path, const char* DebugName) -> FRHIComputePipelineStateRef
    {
        FShaderCompileRequest Req{ Path, "MainCS", EShaderFrequency::Compute };
        if (bHardwareRayQueryAvailable)
        {
            Req.Defines.push_back({ "UNICORN_ENABLE_RAY_QUERY", "1" });
        }
        FShaderPermutationKey RTKey;
        RTKey.SetBool("USE_RAY_QUERY", bHardwareRayQueryAvailable);
        const auto Out = SCM.CompilePermutation(Req, RTKey);
        if (!Out.bSuccess) return nullptr;
        auto Shader = RHI.CreateShader(EShaderFrequency::Compute, Out.SpirvBytes, "MainCS", DebugName);
        if (!Shader) return nullptr;
        return RHI.CreateComputePipelineState(Shader, DebugName);
    };

    InitialPSO  = LoadCS("/Features/PathTracing/ReSTIRPTInitial.usf",  "ReSTIRPT_InitialPSO");
    TemporalPSO = LoadCS("/Features/PathTracing/ReSTIRPTTemporal.usf", "ReSTIRPT_TemporalPSO");
    SpatialPSO  = LoadCS("/Features/PathTracing/ReSTIRPTSpatial.usf",  "ReSTIRPT_SpatialPSO");
    ResolvePSO  = LoadCS("/Features/PathTracing/ReSTIRPTResolve.usf",  "ReSTIRPT_ResolvePSO");

    const auto BlitVSOut = SCM.CompileShader({ "/Features/PathTracing/PathTracingDepthBlit.usf", "MainVS", EShaderFrequency::Vertex });
    const auto BlitPSOut = SCM.CompileShader({ "/Features/PathTracing/PathTracingDepthBlit.usf", "MainPS", EShaderFrequency::Pixel });
    if (BlitVSOut.bSuccess && BlitPSOut.bSuccess)
    {
        FRHIGraphicsPipelineDesc BDesc;
        BDesc.VertexShader = RHI.CreateShader(EShaderFrequency::Vertex, BlitVSOut.SpirvBytes, "MainVS", "RPTDepthBlit_VS");
        BDesc.PixelShader  = RHI.CreateShader(EShaderFrequency::Pixel,  BlitPSOut.SpirvBytes, "MainPS", "RPTDepthBlit_PS");
        BDesc.ColorAttachmentFormats = {};
        BDesc.DepthAttachmentFormat = EPixelFormat::D32_SFLOAT;
        BDesc.CullMode = ECullMode::None;
        BDesc.bDepthTestEnable = true;
        BDesc.bDepthWriteEnable = true;
        BDesc.DepthCompareOp = ECompareOp::Always;
        BDesc.DebugName = "RPTDepthBlit_PSO";
        DepthBlitPSO = RHI.CreateGraphicsPipelineState(BDesc);
    }

    for (uint32 i = 0; i < GMaxFramesInFlight; ++i)
    {
        UniformBuffers[i] = RHI.CreateBuffer({
            sizeof(FReSTIRPTUniformGPU), sizeof(FReSTIRPTUniformGPU),
            EBufferUsageFlags::StorageBuffer | EBufferUsageFlags::CpuVisible,
            FString("ReSTIRPT_Uniform_") + std::to_string(i)
        });
        PointLightBuffers[i] = RHI.CreateBuffer({
            MaxPTPointLights * sizeof(FDDGIPointLightGPU), sizeof(FDDGIPointLightGPU),
            EBufferUsageFlags::StorageBuffer | EBufferUsageFlags::CpuVisible,
            FString("ReSTIRPT_PointLights_") + std::to_string(i)
        });
        DecalBuffers[i] = RHI.CreateBuffer({
            MaxReSTIRPTDecals * sizeof(FDecalEntryGPU), sizeof(FDecalEntryGPU),
            EBufferUsageFlags::StorageBuffer | EBufferUsageFlags::CpuVisible,
            FString("ReSTIRPT_Decals_") + std::to_string(i)
        });
    }

    return LinearRepeatSampler && LinearClampSampler &&
           InitialPSO && TemporalPSO && SpatialPSO && ResolvePSO && DepthBlitPSO &&
           UniformBuffers[0] && PointLightBuffers[0] && DecalBuffers[0];
}

void FReSTIRPTPass::Shutdown()
{
    ResetHistoryResources();
    for (uint32 i = 0; i < GMaxFramesInFlight; ++i)
    {
        DecalBuffers[i].reset();
        PointLightBuffers[i].reset();
        UniformBuffers[i].reset();
    }
    DepthBlitPSO.reset();
    ResolvePSO.reset();
    SpatialPSO.reset();
    TemporalPSO.reset();
    InitialPSO.reset();
    LinearClampSampler.reset();
    LinearRepeatSampler.reset();
}

bool FReSTIRPTPass::EnsureHistoryResources(FDynamicRHI& RHI, uint32 W, uint32 H)
{
    if (CachedSize.X == static_cast<int32>(W) && CachedSize.Y == static_cast<int32>(H) &&
        SurfaceHistory[0] && SurfaceHistory[1] && ReservoirHistory[0] && ReservoirHistory[1] &&
        InitReservoirBuf && SpatialReservoirBuf)
    {
        return true;
    }

    ResetHistoryResources();
    const uint64 Pixels = static_cast<uint64>(W) * static_cast<uint64>(H);

    FRHIBufferDesc SurfDesc;
    SurfDesc.SizeBytes = Pixels * sizeof(FReSTIRPTPrimarySurfaceGPU);
    SurfDesc.Stride    = sizeof(FReSTIRPTPrimarySurfaceGPU);
    SurfDesc.Usage     = EBufferUsageFlags::StorageBuffer;

    FRHIBufferDesc ResDesc;
    ResDesc.SizeBytes = Pixels * sizeof(FReSTIRPTReservoirGPU);
    ResDesc.Stride    = sizeof(FReSTIRPTReservoirGPU);
    ResDesc.Usage     = EBufferUsageFlags::StorageBuffer;

    for (uint32 i = 0; i < 2; ++i)
    {
        SurfDesc.DebugName = "ReSTIRPT_SurfHist_" + std::to_string(i);
        SurfaceHistory[i] = RHI.CreateBuffer(SurfDesc, nullptr);
        ResDesc.DebugName = "ReSTIRPT_ResHist_" + std::to_string(i);
        ReservoirHistory[i] = RHI.CreateBuffer(ResDesc, nullptr);
        bHistoryValid[i] = false;
    }

    ResDesc.DebugName = "ReSTIRPT_InitRes";
    InitReservoirBuf = RHI.CreateBuffer(ResDesc, nullptr);
    ResDesc.DebugName = "ReSTIRPT_SpatialRes";
    SpatialReservoirBuf = RHI.CreateBuffer(ResDesc, nullptr);

    CachedSize = { static_cast<int32>(W), static_cast<int32>(H) };
    HistoryReadIdx = 0;
    return SurfaceHistory[0] && SurfaceHistory[1] && ReservoirHistory[0] && ReservoirHistory[1] &&
           InitReservoirBuf && SpatialReservoirBuf;
}

FRDGTextureHandle FReSTIRPTPass::AddToRDG(
    FRDGBuilder& Builder,
    const FScene& Scene,
    const FGPUScene& GPUScene,
    const FSceneView& View,
    uint64 FrameIndex,
    FRDGTextureHandle* OutSceneDepth,
    bool bEnableDecals,
    FPathTracingGuides* OutGuides)
{
    const uint32 W = static_cast<uint32>(std::max(1, View.ViewportSize.X));
    const uint32 H = static_cast<uint32>(std::max(1, View.ViewportSize.Y));

    FRDGTextureHandle OutHDR = Builder.CreateTexture("PathTracingHDR",
        { W, H, 1, 1, EPixelFormat::R16G16B16A16_SFLOAT,
          ETextureUsageFlags::Storage | ETextureUsageFlags::Sampled | ETextureUsageFlags::RenderTarget });
    FRDGTextureHandle LinearDepthTex = Builder.CreateTexture("ReSTIRPTDepthR32F",
        { W, H, 1, 1, EPixelFormat::R32_SFLOAT,
          ETextureUsageFlags::Storage | ETextureUsageFlags::Sampled });
    FRDGTextureHandle SceneDepthD32 = Builder.CreateTexture("SceneDepth",
        { W, H, 1, 1, EPixelFormat::D32_SFLOAT,
          ETextureUsageFlags::DepthStencil | ETextureUsageFlags::Sampled });
    FRDGTextureHandle GuideAlbedo = Builder.CreateTexture("PTGuideAlbedo",
        { W, H, 1, 1, EPixelFormat::R16G16B16A16_SFLOAT,
          ETextureUsageFlags::Storage | ETextureUsageFlags::Sampled });
    FRDGTextureHandle GuideNormalDepth = Builder.CreateTexture("PTGuideNormalDepth",
        { W, H, 1, 1, EPixelFormat::R32G32B32A32_SFLOAT,
          ETextureUsageFlags::Storage | ETextureUsageFlags::Sampled });
    FRDGTextureHandle GuideEmissive = Builder.CreateTexture("PTGuideEmissive",
        { W, H, 1, 1, EPixelFormat::R16G16B16A16_SFLOAT,
          ETextureUsageFlags::Storage | ETextureUsageFlags::Sampled });
    FRDGTextureHandle GuideMotionVec = Builder.CreateTexture("PTMotionVector",
        { W, H, 1, 1, EPixelFormat::R16G16_SFLOAT,
          ETextureUsageFlags::Storage | ETextureUsageFlags::Sampled });
    if (OutSceneDepth)
    {
        *OutSceneDepth = SceneDepthD32;
    }
    if (OutGuides)
    {
        OutGuides->AlbedoRoughness = GuideAlbedo;
        OutGuides->NormalDepth     = GuideNormalDepth;
        OutGuides->Emissive        = GuideEmissive;
        OutGuides->MotionVector    = GuideMotionVec;
    }

    if (!GDynamicRHI || !InitialPSO || !bHardwareRayQueryAvailable || !GPUScene.HasAccelerationStructure() ||
        !EnsureHistoryResources(*GDynamicRHI, W, H))
    {
        return OutHDR;
    }

    const uint32 Slot    = static_cast<uint32>(FrameIndex % GMaxFramesInFlight);
    const uint32 PrevIdx = HistoryReadIdx;
    const uint32 CurrIdx = 1u - HistoryReadIdx;
    const bool bCanUseHist = bHasPrevCamera && bHistoryValid[PrevIdx];

    FRHIBufferRef ActiveUB = UniformBuffers[Slot];
    FRHIBufferRef ActiveLB = PointLightBuffers[Slot];
    FRHIBufferRef ActiveDB = DecalBuffers[Slot];

    const uint32 LightCount = static_cast<uint32>(std::min<size_t>(Scene.PointLights.size(), MaxPTPointLights));
    TArray<FDDGIPointLightGPU> PackedLights(LightCount);
    for (uint32 i = 0; i < LightCount; ++i)
    {
        const auto& Src = Scene.PointLights[i];
        PackedLights[i].Position = { Src.Position.X, Src.Position.Y, Src.Position.Z };
        PackedLights[i].Radius = Src.Radius;
        PackedLights[i].Color = { Src.Color.X, Src.Color.Y, Src.Color.Z };
        PackedLights[i].Intensity = Src.Intensity;
    }

    TArray<FDecalEntryGPU> PackedDecals;
    if (bEnableDecals && !Scene.Decals.empty())
    {
        TArray<FDecalData> SortedDecals = Scene.Decals;
        std::stable_sort(SortedDecals.begin(), SortedDecals.end(),
            [](const FDecalData& A, const FDecalData& B) { return A.SortOrder < B.SortOrder; });
        const uint32 DecalCount = static_cast<uint32>(std::min<size_t>(SortedDecals.size(), MaxReSTIRPTDecals));
        PackedDecals.resize(DecalCount);
        for (uint32 i = 0; i < DecalCount; ++i)
        {
            const auto& Src = SortedDecals[i];
            PackedDecals[i].InvWorld.StoreFrom(Src.InvDecalMatrix);
            PackedDecals[i].UpStyle = { Src.DecalUp.X, Src.DecalUp.Y, Src.DecalUp.Z, static_cast<float>(static_cast<uint32>(Src.Style)) };
            PackedDecals[i].ColOpacity = { Src.Color.X, Src.Color.Y, Src.Color.Z, Src.Opacity };
            PackedDecals[i].RoughMetal = { Src.Roughness, Src.Metallic, 0.0f, 0.0f };
            PackedDecals[i].TexBlend[0] = Src.AlbedoTexture ? Src.AlbedoTexture->GetBindlessIndex() : 0xFFFFu;
            PackedDecals[i].TexBlend[1] = Src.NormalTexture ? Src.NormalTexture->GetBindlessIndex() : 0xFFFFu;
            PackedDecals[i].TexBlend[2] = Src.ORMTexture    ? Src.ORMTexture->GetBindlessIndex()    : 0xFFFFu;
            PackedDecals[i].TexBlend[3] = static_cast<uint32>(Src.BlendMode);
        }
    }

    FReSTIRPTUniformGPU U{};
    U.InvViewProj.StoreFrom(View.InvViewProjMatrixUnjittered);
    U.ViewProjUnjit.StoreFrom(View.ViewProjMatrixUnjittered);
    U.PrevViewProjUnjit.StoreFrom(bHasPrevCamera ? PrevViewProjUnjit : View.ViewProjMatrixUnjittered);
    U.CameraPos = { View.CameraPosition.X, View.CameraPosition.Y, View.CameraPosition.Z };
    U.NearZ = View.NearZ;
    const FVector PrevCam = bHasPrevCamera ? PrevCameraPos : View.CameraPosition;
    U.PrevCameraPos = { PrevCam.X, PrevCam.Y, PrevCam.Z };
    const FVector LDir = (-Scene.DirectionalLight.Direction).GetSafeNormal();
    U.DirLightDir = { LDir.X, LDir.Y, LDir.Z };
    U.DirLightIntensity = Scene.DirectionalLight.bEnabled ? Scene.DirectionalLight.Intensity : 0.0f;
    U.DirLightColor = { Scene.DirectionalLight.Color.X, Scene.DirectionalLight.Color.Y, Scene.DirectionalLight.Color.Z };
    U.PointLightBufIdx = ActiveLB ? ActiveLB->GetBindlessIndex() : UINT32_MAX;
    U.PointLightCount = LightCount;
    U.ViewportW = W;
    U.ViewportH = H;
    U.FrameIndex = static_cast<uint32>(FrameIndex);
    U.SamplesPerPixel = std::clamp(SamplesPerPixel, 1u, 8u);
    U.MaxBounces = std::clamp(MaxBounces, 1u, 16u);
    U.RRStartBounce = std::clamp(RRStartBounce, 1u, 8u);
    const uint32 RisM = std::clamp(EmissiveRISCandidates, 1u, 64u);
    const uint32 PsrThreshU8 = static_cast<uint32>(std::clamp(PSRRoughnessThreshold, 0.0f, 1.0f) * 255.0f + 0.5f) & 0xFFu;
    U.ModeFlags = (bEnableEmissiveNEE ? 2u : 0u) | (bEnableSky ? 4u : 0u) |
                  (bEnablePSR ? 8u : 0u) | (PsrThreshU8 << 8u) | (RisM << 16u);
    U.TLASSlot = GPUScene.GetActiveTLASSlot();
    U.LinearRepeatSamplerIdx   = LinearRepeatSampler->GetBindlessIndex();
    U.LinearClampSamplerIdx    = LinearClampSampler->GetBindlessIndex();
    U.GPUSceneInstanceBufIdx   = GPUScene.InstanceBuffer ? GPUScene.InstanceBuffer->GetBindlessIndex() : UINT32_MAX;
    U.GPUSceneVertexBufIdx     = GPUScene.VertexPoolBuffer ? GPUScene.VertexPoolBuffer->GetBindlessIndex() : UINT32_MAX;
    U.GPUSceneRTIndexBufIdx    = GPUScene.RTIndexBuffer ? GPUScene.RTIndexBuffer->GetBindlessIndex() : UINT32_MAX;
    U.GPUSceneRTTriMatBufIdx   = GPUScene.RTTriangleMaterialBuffer ? GPUScene.RTTriangleMaterialBuffer->GetBindlessIndex() : UINT32_MAX;
    U.GPUSceneMaterialBufIdx   = GPUScene.MaterialBuffer ? GPUScene.MaterialBuffer->GetBindlessIndex() : UINT32_MAX;
    U.GPUSceneRTInstInfoBufIdx = GPUScene.RTInstanceInfoBuffer ? GPUScene.RTInstanceInfoBuffer->GetBindlessIndex() : UINT32_MAX;
    U.EmissiveTriBufIdx        = GPUScene.HasEmissiveTriangles() ? GPUScene.EmissiveTriangleBuffer->GetBindlessIndex() : UINT32_MAX;
    U.EmissiveTriCount         = GPUScene.HasEmissiveTriangles() ? GPUScene.GetEmissiveTriangleCount() : 0u;
    U.EmissiveTriLookupBufIdx  = (GPUScene.HasEmissiveTriangles() && GPUScene.RTTriangleEmissiveIndexBuffer) ? GPUScene.RTTriangleEmissiveIndexBuffer->GetBindlessIndex() : UINT32_MAX;
    FRHIBufferRef SkinRTBuf    = GPUScene.GetActiveSkinnedRTBuffer();
    U.SkinnedRTInstBufIdx      = (SkinRTBuf && GPUScene.GetActiveSkinnedRTCount() > 0u) ? SkinRTBuf->GetBindlessIndex() : UINT32_MAX;
    U.SkinnedRTInstCount       = GPUScene.GetActiveSkinnedRTCount();
    U.DecalBufIdx              = (ActiveDB && !PackedDecals.empty()) ? ActiveDB->GetBindlessIndex() : UINT32_MAX;
    U.DecalCount               = static_cast<uint32>(PackedDecals.size());
    U.MaxTemporalM             = std::clamp(MaxTemporalM, 1u, 64u);
    U.SpatialNeighbors         = std::clamp(SpatialNeighbors, 0u, 8u);
    U.SpatialRadiusPx          = std::clamp(SpatialRadiusPx, 1u, 64u);
    U.ReuseFlags               = (bEnableTemporalReuse ? 1u : 0u) | (bEnableSpatialReuse ? 2u : 0u) | (bCanUseHist ? 4u : 0u);
    U.SkyTint                  = { 1.0f, 1.0f, 1.0f };
    U.TimeSec                  = View.TimeSeconds;

    FRHIBufferRef CurrSurfBuf = SurfaceHistory[CurrIdx];
    FRHIBufferRef PrevSurfBuf = SurfaceHistory[PrevIdx];
    FRHIBufferRef CurrResBuf  = ReservoirHistory[CurrIdx];
    FRHIBufferRef PrevResBuf  = ReservoirHistory[PrevIdx];
    FRHIBufferRef InitResBuf  = InitReservoirBuf;
    FRHIBufferRef SpatResBuf  = SpatialReservoirBuf;

    // Register all persistent buffers as first-class RDG resources for exact barriers
    FRDGBufferHandle CurrSurfH = Builder.RegisterExternalBuffer("RPT_CurrSurf",   CurrSurfBuf, bHistoryValid[CurrIdx] ? ERHIAccess::SRVCompute : ERHIAccess::UAVCompute);
    FRDGBufferHandle PrevSurfH = Builder.RegisterExternalBuffer("RPT_PrevSurf",   PrevSurfBuf, bHistoryValid[PrevIdx] ? ERHIAccess::SRVCompute : ERHIAccess::UAVCompute);
    FRDGBufferHandle InitResH  = Builder.RegisterExternalBuffer("RPT_InitRes",    InitResBuf,  bHasRenderedAnyFrame ? ERHIAccess::SRVCompute : ERHIAccess::UAVCompute);
    FRDGBufferHandle CurrResH  = Builder.RegisterExternalBuffer("RPT_CurrRes",    CurrResBuf,  bHistoryValid[CurrIdx] ? ERHIAccess::SRVCompute : ERHIAccess::UAVCompute);
    FRDGBufferHandle PrevResH  = Builder.RegisterExternalBuffer("RPT_PrevRes",    PrevResBuf,  bHistoryValid[PrevIdx] ? ERHIAccess::SRVCompute : ERHIAccess::UAVCompute);
    FRDGBufferHandle SpatResH  = Builder.RegisterExternalBuffer("RPT_SpatialRes", SpatResBuf,  bHasRenderedAnyFrame ? ERHIAccess::SRVCompute : ERHIAccess::UAVCompute);
    Builder.QueueBufferExtraction(CurrSurfH, ERHIAccess::SRVCompute);
    Builder.QueueBufferExtraction(CurrResH,  ERHIAccess::SRVCompute);
    Builder.QueueBufferExtraction(InitResH,  ERHIAccess::SRVCompute);
    Builder.QueueBufferExtraction(SpatResH,  ERHIAccess::SRVCompute);

    const uint32 GroupsX = (W + 7u) / 8u;
    const uint32 GroupsY = (H + 7u) / 8u;

    // 1. Primary hit + Direct NEE + Multi-bounce reconnection candidate sampling
    Builder.AddPass("ReSTIRPT_InitialTrace", {},
        { { LinearDepthTex, ERHIAccess::UAVCompute },
          { GuideAlbedo, ERHIAccess::UAVCompute },
          { GuideNormalDepth, ERHIAccess::UAVCompute },
          { GuideEmissive, ERHIAccess::UAVCompute },
          { GuideMotionVec, ERHIAccess::UAVCompute } },
        {}, { { CurrSurfH, ERHIAccess::UAVCompute }, { InitResH, ERHIAccess::UAVCompute } },
        [this, ActiveUB, ActiveLB, ActiveDB, U,
         PackedLights = std::move(PackedLights),
         PackedDecals = std::move(PackedDecals),
         CurrSurfBuf, InitResBuf, LinearDepthTex, GuideAlbedo, GuideNormalDepth, GuideEmissive, GuideMotionVec, GroupsX, GroupsY](FRDGPassExecuteContext& Ctx)
    {
        auto& Cmd = Ctx.RHICmdList;
        Cmd.UpdateBuffer(ActiveUB, &U, sizeof(U));
        if (ActiveLB && !PackedLights.empty())
        {
            Cmd.UpdateBuffer(ActiveLB, PackedLights.data(), PackedLights.size() * sizeof(FDDGIPointLightGPU));
        }
        if (ActiveDB && !PackedDecals.empty())
        {
            Cmd.UpdateBuffer(ActiveDB, PackedDecals.data(), PackedDecals.size() * sizeof(FDecalEntryGPU));
        }
        Cmd.SetComputePipeline(InitialPSO);
        FReSTIRPTInitialPC PC{};
        PC.UniformBufIdx        = ActiveUB->GetBindlessIndex();
        PC.OutSurfBufIdx        = CurrSurfBuf->GetBindlessIndex();
        PC.OutResBufIdx         = InitResBuf->GetBindlessIndex();
        PC.OutDepthUavIdx       = Ctx.GetTexture(LinearDepthTex)->GetBindlessUAVIndex();
        PC.OutAlbedoRoughUavIdx = Ctx.GetTexture(GuideAlbedo)->GetBindlessUAVIndex();
        PC.OutNormalDepthUavIdx = Ctx.GetTexture(GuideNormalDepth)->GetBindlessUAVIndex();
        PC.OutEmissiveUavIdx    = Ctx.GetTexture(GuideEmissive)->GetBindlessUAVIndex();
        PC.OutMotionVecUavIdx   = Ctx.GetTexture(GuideMotionVec)->GetBindlessUAVIndex();
        Cmd.SetPushConstants(&PC, sizeof(PC));
        Cmd.Dispatch(GroupsX, GroupsY, 1u);
    });

    // 2. Temporal reuse (writes pure temporal history to CurrResBuf)
    Builder.AddPass("ReSTIRPT_TemporalReuse",
        { { GuideMotionVec, ERHIAccess::SRVCompute } }, {},
        { { CurrSurfH, ERHIAccess::SRVCompute }, { PrevSurfH, ERHIAccess::SRVCompute },
          { InitResH, ERHIAccess::SRVCompute },  { PrevResH, ERHIAccess::SRVCompute } },
        { { CurrResH, ERHIAccess::UAVCompute } },
        [this, ActiveUB, CurrSurfBuf, PrevSurfBuf, InitResBuf, PrevResBuf, CurrResBuf, GuideMotionVec, GroupsX, GroupsY](FRDGPassExecuteContext& Ctx)
    {
        auto& Cmd = Ctx.RHICmdList;
        Cmd.SetComputePipeline(TemporalPSO);
        FReSTIRPTTemporalPC PC{};
        PC.UniformBufIdx  = ActiveUB->GetBindlessIndex();
        PC.CurrSurfBufIdx = CurrSurfBuf->GetBindlessIndex();
        PC.PrevSurfBufIdx = PrevSurfBuf->GetBindlessIndex();
        PC.InitResBufIdx  = InitResBuf->GetBindlessIndex();
        PC.PrevResBufIdx  = PrevResBuf->GetBindlessIndex();
        PC.OutResBufIdx   = CurrResBuf->GetBindlessIndex();
        PC.MotionVecIdx   = GuideMotionVec.IsValid() ? Ctx.GetTexture(GuideMotionVec)->GetBindlessIndex() : UINT32_MAX;
        Cmd.SetPushConstants(&PC, sizeof(PC));
        Cmd.Dispatch(GroupsX, GroupsY, 1u);
    });

    // 3. Spatial reuse (reads pure temporal history, writes SpatialReservoirBuf)
    Builder.AddPass("ReSTIRPT_SpatialReuse", {}, {},
        { { CurrSurfH, ERHIAccess::SRVCompute }, { CurrResH, ERHIAccess::SRVCompute } },
        { { SpatResH, ERHIAccess::UAVCompute } },
        [this, ActiveUB, CurrSurfBuf, CurrResBuf, SpatResBuf, GroupsX, GroupsY](FRDGPassExecuteContext& Ctx)
    {
        auto& Cmd = Ctx.RHICmdList;
        Cmd.SetComputePipeline(SpatialPSO);
        FReSTIRPTSpatialPC PC{};
        PC.UniformBufIdx  = ActiveUB->GetBindlessIndex();
        PC.CurrSurfBufIdx = CurrSurfBuf->GetBindlessIndex();
        PC.SrcResBufIdx   = CurrResBuf->GetBindlessIndex();
        PC.DstResBufIdx   = SpatResBuf->GetBindlessIndex();
        Cmd.SetPushConstants(&PC, sizeof(PC));
        Cmd.Dispatch(GroupsX, GroupsY, 1u);
    });

    // 4. Resolve direct + resampled path suffix into PathTracingHDR
    Builder.AddPass("ReSTIRPT_Resolve", {}, { { OutHDR, ERHIAccess::UAVCompute } },
        { { CurrSurfH, ERHIAccess::SRVCompute }, { SpatResH, ERHIAccess::SRVCompute } }, {},
        [this, ActiveUB, CurrSurfBuf, SpatResBuf, OutHDR, GroupsX, GroupsY](FRDGPassExecuteContext& Ctx)
    {
        auto& Cmd = Ctx.RHICmdList;
        Cmd.SetComputePipeline(ResolvePSO);
        FReSTIRPTResolvePC PC{};
        PC.UniformBufIdx  = ActiveUB->GetBindlessIndex();
        PC.CurrSurfBufIdx = CurrSurfBuf->GetBindlessIndex();
        PC.FinalResBufIdx = SpatResBuf->GetBindlessIndex();
        PC.OutHDRUavIdx   = Ctx.GetTexture(OutHDR)->GetBindlessUAVIndex();
        Cmd.SetPushConstants(&PC, sizeof(PC));
        Cmd.Dispatch(GroupsX, GroupsY, 1u);
    });

    if (DepthBlitPSO)
    {
        Builder.AddPass("ReSTIRPT_DepthBlit",
            { { LinearDepthTex, ERHIAccess::SRVGraphics } },
            { { SceneDepthD32, ERHIAccess::DSVWrite } },
            [this, LinearDepthTex, SceneDepthD32, W, H](FRDGPassExecuteContext& Ctx)
        {
            auto& Cmd = Ctx.RHICmdList;
            FRHIRenderingInfo Info{};
            Info.RenderArea = { static_cast<int32>(W), static_cast<int32>(H) };
            Info.DepthAttachment = { Ctx.GetTexture(SceneDepthD32), ELoadOp::Clear, EStoreOp::Store, 0.0f };
            Cmd.BeginRendering(Info);
            Cmd.SetViewport(0, 0, static_cast<float>(W), static_cast<float>(H));
            Cmd.SetScissor(0, 0, W, H);
            Cmd.SetGraphicsPipeline(DepthBlitPSO);
            FReSTIRPTDepthBlitPC PC{};
            PC.DepthTexIdx = Ctx.GetTexture(LinearDepthTex)->GetBindlessIndex();
            PC.Width = W;
            PC.Height = H;
            Cmd.SetPushConstants(&PC, sizeof(PC));
            Cmd.Draw(3, 1, 0, 0);
            Cmd.EndRendering();
        });
    }

    bHistoryValid[CurrIdx] = true;
    bHasRenderedAnyFrame = true;
    HistoryReadIdx = CurrIdx;
    PrevViewProjUnjit = View.ViewProjMatrixUnjittered;
    PrevCameraPos = View.CameraPosition;
    bHasPrevCamera = true;
    return OutHDR;
}
