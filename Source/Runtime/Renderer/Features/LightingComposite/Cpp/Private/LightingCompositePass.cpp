#include "LightingCompositePass.h"
#include "DynamicRHI.h"
#include "GPUScene.h"
#include "ShaderCompiler.h"
#include "SharedGpuTypes.h"

namespace
{
    struct FLightingCompositePC
    {
        uint32 DirectHDRIdx;
        uint32 GBufferAIdx;
        uint32 GBufferBIdx;
        uint32 GBufferCIdx;
        uint32 DepthIdx;
        uint32 SSGIIIdx;
        uint32 DDGIIIdx;
        uint32 OutHDRUavIdx;
        uint32 LinearSamplerIdx;
        uint32 NearestSamplerIdx;
        uint32 BlendMode;
        uint32 ViewportWidth;
        uint32 ViewportHeight;
        float GIIntensity;
        uint32 bHasSSGI;
        uint32 bHasDDGI;
        float SkyIBLScale;
        uint32 UniformBufIdx;
        uint32 SpecReflIdx;
        uint32 BRDFLUTIdx;
        uint32 bHasSpecRefl;
        uint32 PadRefl;
    };
}

FLightingCompositePass::FLightingCompositePass()
{
    Desc.TypeName = "LightingCompositePass";
    Desc.StageId = "LightingComposite";
    Desc.DisplayName = LOCTEXT("Pass_LightComp", "光照合成阶段: PBR+GI+镜面合成");
    Desc.Category = LOCTEXT("Cat_Composite", "光照合成");
    Desc.BriefDescription = LOCTEXT("Pass_LightComp_Brief",
        "将直接光、SSGI/ReSTIR/DDGI 漫反射间接光（扣除镜面菲涅尔能量）与独立 SpecularReflection 阶段高光反射合成至双缓冲 CompositeHDR。");
    Desc.Inputs = {
        { "SceneColorHDR",           LOCTEXT("Pin_HDR", "高动态光照颜色 (HDR)"), LOCTEXT("Pin_HDR_D", "直接光"), EPassPinDirection::Input, EPassResourceKind::Texture2D, EPixelFormat::R16G16B16A16_SFLOAT },
        { "GBuffer_AlbedoMetallic",  LOCTEXT("Pin_GBuffer_AlbedoMetallic", "基础色/金属度 (AlbedoMetallic)"), LOCTEXT("Pin_GBA_D", "漫反射反照率"), EPassPinDirection::Input, EPassResourceKind::Texture2D, EPixelFormat::R8G8B8A8_UNORM },
        { "GBuffer_NormalRoughness", LOCTEXT("Pin_GBuffer_NormalRoughness", "法线/粗糙度/清漆 (NormalRoughness)"), LOCTEXT("Pin_GBB_D", "天空回退法线"), EPassPinDirection::Input, EPassResourceKind::Texture2D, EPixelFormat::R16G16B16A16_UNORM },
        { "GBuffer_EmissiveAO",      LOCTEXT("Pin_GBuffer_EmissiveAO", "自发光/AO (EmissiveAO)"), LOCTEXT("Pin_GBC_D", "环境遮蔽 AO 与自发光"), EPassPinDirection::Input, EPassResourceKind::Texture2D, EPixelFormat::R16G16B16A16_SFLOAT },
        { "SSGIIrradiance",          LOCTEXT("Pin_SSGI", "SSGI/ReSTIR 间接辐照度"), LOCTEXT("Pin_SSGI_D", "可选屏幕空间/ReSTIR GI"), EPassPinDirection::Input, EPassResourceKind::Texture2D, EPixelFormat::R16G16B16A16_SFLOAT, 0.5f, true },
        { "DDGIIrradiance",          LOCTEXT("Pin_DDGI", "DDGI 间接辐照度"), LOCTEXT("Pin_DDGI_D", "可选探针 GI"), EPassPinDirection::Input, EPassResourceKind::Texture2D, EPixelFormat::R16G16B16A16_SFLOAT, 1.0f, true },
        { "SpecularReflectionHDR",   LOCTEXT("Pin_SpecReflHDR", "镜面反射 HDR"), LOCTEXT("Pin_SpecReflHDR_D", "可选独立镜面反射"), EPassPinDirection::Input, EPassResourceKind::Texture2D, EPixelFormat::R16G16B16A16_SFLOAT, 1.0f, true },
        { "IBL_BRDFLUT",             LOCTEXT("Pin_BRDFLUT", "Split-Sum BRDF LUT"), LOCTEXT("Pin_BRDFLUT_D", "可选预积分 BRDF LUT"), EPassPinDirection::Input, EPassResourceKind::Texture2D, EPixelFormat::R16G16_SFLOAT, 1.0f, true }
    };
    Desc.Outputs = {
        { "CompositeHDR", LOCTEXT("Pin_CompHDR", "合成 HDR 颜色"), LOCTEXT("Pin_CompHDR_D", "含 GI 与反射的线性 HDR 画面"), EPassPinDirection::Output, EPassResourceKind::Texture2D, EPixelFormat::R16G16B16A16_SFLOAT }
    };
    Desc.PrivateResources = {
        { "CompositeHistory[2]", LOCTEXT("Res_CompHist", "双缓冲合成 HDR 历史"), EPassResourceKind::Texture2D, "全分辨率 RGBA16F ×2", 0, 16 * 1024 * 1024, true }
    };
}

FPassMemoryFootprint FLightingCompositePass::GetMemoryFootprint(const FIntPoint& ViewportSize) const
{
    const uint64 Pixels = static_cast<uint64>(std::max(1, ViewportSize.X)) * static_cast<uint64>(std::max(1, ViewportSize.Y));
    FPassMemoryFootprint FP{};
    // Double-buffered CompositeHistory (RGBA16F x2)
    FP.GpuPersistentBytes = Pixels * (8ull * 2ull);
    FP.GpuTransientEstBytes = 0;
    return FP;
}

bool FLightingCompositePass::Initialize(FDynamicRHI& RHI)
{
    bHardwareRayQueryAvailable = RHI.GetCapabilities().bRayQuery;
    LinearClampSampler  = RHI.CreateSampler({ ESamplerFilter::Linear,  ESamplerAddressMode::ClampToEdge, 1.0f });
    LinearRepeatSampler = RHI.CreateSampler({ ESamplerFilter::Linear,  ESamplerAddressMode::Repeat,      4.0f });
    NearestClampSampler = RHI.CreateSampler({ ESamplerFilter::Nearest, ESamplerAddressMode::ClampToEdge, 1.0f });

    auto& SCM = FShaderCompilerManager::Get();
    const auto Out = SCM.CompileShader({ "/Features/LightingComposite/LightingComposite.usf", "MainCS", EShaderFrequency::Compute });
    if (!Out.bSuccess)
    {
        return false;
    }
    CompositePSO = RHI.CreateComputePipelineState(
        RHI.CreateShader(EShaderFrequency::Compute, Out.SpirvBytes, "MainCS", "LightingComposite_CS"), "LightingComposite_PSO");

    for (uint32 i = 0; i < GMaxFramesInFlight; ++i)
    {
        UniformBuffers[i] = RHI.CreateBuffer({
            sizeof(FLightingCompositeUniformGPU), sizeof(FLightingCompositeUniformGPU),
            EBufferUsageFlags::StorageBuffer | EBufferUsageFlags::CpuVisible,
            FString("LightingComposite_Uniform_") + std::to_string(i)
        });
    }
    return LinearClampSampler && NearestClampSampler && CompositePSO && UniformBuffers[0];
}

void FLightingCompositePass::Shutdown()
{
    for (uint32 i = 0; i < GMaxFramesInFlight; ++i)
    {
        UniformBuffers[i].reset();
    }
    CompositePSO.reset();
    NearestClampSampler.reset();
    LinearRepeatSampler.reset();
    LinearClampSampler.reset();
}

void FLightingCompositePass::AddToRDG(
    FRDGBuilder& Builder,
    const FGBufferTargets& GBuffer,
    FRDGTextureHandle DirectHDR,
    FRDGTextureHandle SSGIIrradiance,
    FRDGTextureHandle DDGIIrradiance,
    FRDGTextureHandle OutputCompositeHDR,
    const FSceneView& View,
    EGIBlendMode Mode,
    float GIIntensity,
    float SkyIBLScale,
    FRDGTextureHandle SpecReflHDR,
    FRDGTextureHandle BRDFLUT,
    const FScene* Scene,
    const FGPUScene* GPUScene,
    uint64 FrameIndex)
{
    if (!CompositePSO || !OutputCompositeHDR.IsValid())
    {
        return;
    }

    const uint32 W = static_cast<uint32>(std::max(1, View.ViewportSize.X));
    const uint32 H = static_cast<uint32>(std::max(1, View.ViewportSize.Y));

    const uint32 Slot = static_cast<uint32>(FrameCounter++ % GMaxFramesInFlight);
    FRHIBufferRef ActiveUB = UniformBuffers[Slot];
    const FVector SunDirForU = Scene
        ? (-Scene->DirectionalLight.Direction).GetSafeNormal()
        : FVector(0.35f, -0.45f, 0.82f).GetSafeNormal();
    const float SunIntForU = Scene ? Scene->DirectionalLight.Intensity : 1.5f;
    const FVector SunColForU = Scene
        ? FVector(Scene->DirectionalLight.Color.X, Scene->DirectionalLight.Color.Y, Scene->DirectionalLight.Color.Z)
        : FVector(1.0f, 0.96f, 0.90f);
    const bool bUseRT = bHardwareRayQueryAvailable && GPUScene && GPUScene->HasAccelerationStructure();

    FLightingCompositeUniformGPU U{};
    U.InvViewProj.StoreFrom(View.InvViewProjMatrix);
    U.ViewProj.StoreFrom(View.ViewProjMatrix);
    U.PrevViewProj.StoreFrom(View.PrevViewProjMatrix);
    U.CameraPos                = { View.CameraPosition.X, View.CameraPosition.Y, View.CameraPosition.Z };
    U.NearZ                    = View.NearZ;
    U.DirLightDir              = { SunDirForU.X, SunDirForU.Y, SunDirForU.Z };
    U.DirLightIntensity        = SunIntForU;
    U.DirLightColor            = { SunColForU.X, SunColForU.Y, SunColForU.Z };
    U.FrameIndex               = static_cast<uint32>(FrameIndex);
    U.bUseHardwareRayQuery     = bUseRT ? 1u : 0u;
    U.TLASSlot                 = GPUScene ? GPUScene->GetActiveTLASSlot() : 0u;
    U.LinearRepeatSamplerIdx   = LinearRepeatSampler ? LinearRepeatSampler->GetBindlessIndex() : LinearClampSampler->GetBindlessIndex();
    U.GPUSceneInstanceBufIdx   = (GPUScene && GPUScene->InstanceBuffer) ? GPUScene->InstanceBuffer->GetBindlessIndex() : UINT32_MAX;
    U.GPUSceneVertexBufIdx     = (GPUScene && GPUScene->VertexPoolBuffer) ? GPUScene->VertexPoolBuffer->GetBindlessIndex() : UINT32_MAX;
    U.GPUSceneRTIndexBufIdx    = (GPUScene && GPUScene->RTIndexBuffer) ? GPUScene->RTIndexBuffer->GetBindlessIndex() : UINT32_MAX;
    U.GPUSceneRTTriMatBufIdx   = (GPUScene && GPUScene->RTTriangleMaterialBuffer) ? GPUScene->RTTriangleMaterialBuffer->GetBindlessIndex() : UINT32_MAX;
    U.GPUSceneMaterialBufIdx   = (GPUScene && GPUScene->MaterialBuffer) ? GPUScene->MaterialBuffer->GetBindlessIndex() : UINT32_MAX;
    U.GPUSceneRTInstInfoBufIdx = (GPUScene && GPUScene->RTInstanceInfoBuffer) ? GPUScene->RTInstanceInfoBuffer->GetBindlessIndex() : UINT32_MAX;
    {
        FRHIBufferRef SkinRTBuf = GPUScene ? GPUScene->GetActiveSkinnedRTBuffer() : nullptr;
        U.SkinnedRTInstBufIdx  = (SkinRTBuf && GPUScene->GetActiveSkinnedRTCount() > 0u) ? SkinRTBuf->GetBindlessIndex() : UINT32_MAX;
        U.SkinnedRTInstCount   = GPUScene ? GPUScene->GetActiveSkinnedRTCount() : 0u;
    }
    U.Pad0 = 0u;

    TArray<FRDGTextureUsage> Reads = {
        { DirectHDR,          ERHIAccess::SRVCompute },
        { GBuffer.GBufferA,   ERHIAccess::SRVCompute },
        { GBuffer.GBufferB,   ERHIAccess::SRVCompute },
        { GBuffer.GBufferC,   ERHIAccess::SRVCompute },
        { GBuffer.SceneDepth, ERHIAccess::SRVCompute }
    };
    const bool bHasSSGI = SSGIIrradiance.IsValid();
    const bool bHasDDGI = DDGIIrradiance.IsValid();
    const bool bHasSpecRefl = SpecReflHDR.IsValid() && BRDFLUT.IsValid();
    if (bHasSSGI) Reads.push_back({ SSGIIrradiance, ERHIAccess::SRVCompute });
    if (bHasDDGI) Reads.push_back({ DDGIIrradiance, ERHIAccess::SRVCompute });
    if (bHasSpecRefl)
    {
        Reads.push_back({ SpecReflHDR, ERHIAccess::SRVCompute });
        Reads.push_back({ BRDFLUT,     ERHIAccess::SRVCompute });
    }

    Builder.AddPass("LightingCompositePass", Reads, { { OutputCompositeHDR, ERHIAccess::UAVCompute } },
        [this, ActiveUB, U, DirectHDR, GBuffer, SSGIIrradiance, DDGIIrradiance, SpecReflHDR, BRDFLUT, OutputCompositeHDR, W, H, Mode, GIIntensity, SkyIBLScale, bHasSSGI, bHasDDGI, bHasSpecRefl](FRDGPassExecuteContext& Ctx)
    {
        auto& Cmd = Ctx.RHICmdList;
        if (ActiveUB)
        {
            Cmd.UpdateBuffer(ActiveUB, &U, sizeof(U));
        }
        Cmd.SetComputePipeline(CompositePSO);
        const uint32 DirectIdx = Ctx.GetTexture(DirectHDR)->GetBindlessIndex();
        FLightingCompositePC PC{};
        PC.DirectHDRIdx      = DirectIdx;
        PC.GBufferAIdx       = Ctx.GetTexture(GBuffer.GBufferA)->GetBindlessIndex();
        PC.GBufferBIdx       = Ctx.GetTexture(GBuffer.GBufferB)->GetBindlessIndex();
        PC.GBufferCIdx       = Ctx.GetTexture(GBuffer.GBufferC)->GetBindlessIndex();
        PC.DepthIdx          = Ctx.GetTexture(GBuffer.SceneDepth)->GetBindlessIndex();
        PC.SSGIIIdx          = bHasSSGI ? Ctx.GetTexture(SSGIIrradiance)->GetBindlessIndex() : DirectIdx;
        PC.DDGIIIdx          = bHasDDGI ? Ctx.GetTexture(DDGIIrradiance)->GetBindlessIndex() : DirectIdx;
        PC.OutHDRUavIdx      = Ctx.GetTexture(OutputCompositeHDR)->GetBindlessUAVIndex();
        PC.LinearSamplerIdx  = LinearClampSampler->GetBindlessIndex();
        PC.NearestSamplerIdx = NearestClampSampler->GetBindlessIndex();
        PC.BlendMode         = static_cast<uint32>(Mode);
        PC.ViewportWidth     = W;
        PC.ViewportHeight    = H;
        PC.GIIntensity       = std::max(0.0f, GIIntensity);
        PC.bHasSSGI          = bHasSSGI ? 1u : 0u;
        PC.bHasDDGI          = bHasDDGI ? 1u : 0u;
        PC.SkyIBLScale       = std::clamp(SkyIBLScale, 0.0f, 1.0f);
        PC.UniformBufIdx     = ActiveUB ? ActiveUB->GetBindlessIndex() : UINT32_MAX;
        PC.SpecReflIdx       = bHasSpecRefl ? Ctx.GetTexture(SpecReflHDR)->GetBindlessIndex() : DirectIdx;
        PC.BRDFLUTIdx        = bHasSpecRefl ? Ctx.GetTexture(BRDFLUT)->GetBindlessIndex() : DirectIdx;
        PC.bHasSpecRefl      = bHasSpecRefl ? 1u : 0u;
        PC.PadRefl           = 0u;
        Cmd.SetPushConstants(&PC, sizeof(PC));
        Cmd.Dispatch((W + 7u) / 8u, (H + 7u) / 8u, 1u);
    });
}
