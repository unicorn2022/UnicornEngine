#include "LightingCompositePass.h"
#include "UE59ExtendedGpuTypes.h"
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

    struct FSkyIBLPrefilterPC
    {
        uint32 SrcMipIdx;
        uint32 DstMipUavIdx;
        uint32 DstSize;
        float Roughness;
        float SunDirX;
        float SunDirY;
        float SunDirZ;
        float SunIntensity;
        float SunColR;
        float SunColG;
        float SunColB;
        uint32 LinearSamplerIdx;
    };

    struct FSpecularReflectionPC
    {
        uint32 GBufferAIdx;
        uint32 GBufferBIdx;
        uint32 DepthIdx;
        uint32 PrevHDRIdx;
        uint32 PrefilteredSkyIdx;
        uint32 OutReflUavIdx;
        uint32 LinearSamplerIdx;
        uint32 NearestSamplerIdx;
        uint32 ViewportWidth;
        uint32 ViewportHeight;
        uint32 UniformBufIdx;
        uint32 SkyMipCount;
        uint32 bHasPrevHDR;
        uint32 bHasSkyIBL;
        float SkyIBLScale;
        uint32 Pad0;
        uint32 SHARCUniformBufIdx;
        uint32 SHARCTableBufIdx;
        uint32 OutSpecReservoirBufIdx;
        uint32 PadSpec;
    };

    struct FSpecSpatialReusePC
    {
        uint32 UniformBufIdx;
        uint32 SpecReservoirBufIdx;
        uint32 InReflTexIdx;
        uint32 DepthIdx;
        uint32 GBufferBIdx;
        uint32 OutReflUavIdx;
        uint32 ViewportWidth;
        uint32 ViewportHeight;
        uint32 OutSpecReservoirUavIdx;
        uint32 Pad0;
        uint32 Pad1;
        uint32 Pad2;
    };
    static_assert(sizeof(FSpecSpatialReusePC) == 48, "FSpecSpatialReusePC must be 48 bytes");

    struct FSpecReflTemporalPC
    {
        uint32 CurrReflIdx;
        uint32 PrevReflIdx;
        uint32 MotionVecIdx;
        uint32 DepthIdx;
        uint32 GBufferBIdx;
        uint32 PrevDepthNormIdx;
        uint32 OutReflUavIdx;
        uint32 OutDepthNormUavIdx;
        uint32 LinearSamplerIdx;
        uint32 ViewportWidth;
        uint32 ViewportHeight;
        uint32 bHasHistory;
        float  NearZ;
        uint32 SpecTempUniformBufIdx;
        uint32 CurrSpecResBufIdx;
        uint32 PrevSpecResBufIdx;
        uint32 OutSpecResUavIdx;
        uint32 Pad0;
        uint32 Pad1;
        uint32 Pad2;
    };
    static_assert(sizeof(FSpecReflTemporalPC) == 80, "FSpecReflTemporalPC must be 80 bytes");
}

FLightingCompositePass::FLightingCompositePass()
{
    Desc.TypeName = "LightingCompositePass";
    Desc.StageId = "LightingComposite";
    Desc.DisplayName = LOCTEXT("Pass_LightComp", "光照合成阶段: PBR+GI 合成");
    Desc.Category = LOCTEXT("Cat_Composite", "光照合成");
    Desc.BriefDescription = LOCTEXT("Pass_LightComp_Brief",
        "将直接光（含 CSM 阴影与高光 IBL）与 SSGI/DDGI 漫反射间接光按当前模式与命中置信度合成至双缓冲 CompositeHDR，作为下帧 SSGI 多弹射能量反馈源。");
    Desc.Inputs = {
        { "SceneColorHDR",  LOCTEXT("Pin_HDR", "高动态光照颜色 (HDR)"), LOCTEXT("Pin_HDR_D", "直接光 + 高光 IBL"), EPassPinDirection::Input, EPassResourceKind::Texture2D, EPixelFormat::R16G16B16A16_SFLOAT },
        { "GBuffer_AlbedoMetallic",  LOCTEXT("Pin_GBuffer_AlbedoMetallic", "基础色/金属度 (AlbedoMetallic)"), LOCTEXT("Pin_GBA_D", "漫反射反照率"), EPassPinDirection::Input, EPassResourceKind::Texture2D, EPixelFormat::R8G8B8A8_UNORM },
        { "GBuffer_NormalRoughness", LOCTEXT("Pin_GBuffer_NormalRoughness", "法线/粗糙度/清漆 (NormalRoughness)"), LOCTEXT("Pin_GBB_D", "天空回退法线"), EPassPinDirection::Input, EPassResourceKind::Texture2D, EPixelFormat::R16G16B16A16_UNORM },
        { "GBuffer_EmissiveAO",      LOCTEXT("Pin_GBuffer_EmissiveAO", "自发光/AO (EmissiveAO)"), LOCTEXT("Pin_GBC_D", "环境遮蔽 AO 与自发光"), EPassPinDirection::Input, EPassResourceKind::Texture2D, EPixelFormat::R16G16B16A16_SFLOAT },
        { "SSGIIrradiance", LOCTEXT("Pin_SSGI", "SSGI 间接辐照度"),         LOCTEXT("Pin_SSGI_D", "可选屏幕空间 GI"), EPassPinDirection::Input, EPassResourceKind::Texture2D, EPixelFormat::R16G16B16A16_SFLOAT, 0.5f },
        { "DDGIIrradiance", LOCTEXT("Pin_DDGI", "DDGI 间接辐照度"),         LOCTEXT("Pin_DDGI_D", "可选探针 GI"), EPassPinDirection::Input, EPassResourceKind::Texture2D, EPixelFormat::R16G16B16A16_SFLOAT }
    };
    Desc.Outputs = {
        { "CompositeHDR", LOCTEXT("Pin_CompHDR", "合成 HDR 颜色"), LOCTEXT("Pin_CompHDR_D", "含 GI 间接光的线性 HDR 画面"), EPassPinDirection::Output, EPassResourceKind::Texture2D, EPixelFormat::R16G16B16A16_SFLOAT }
    };
    Desc.PrivateResources = {
        { "CompositeHistory[2]", LOCTEXT("Res_CompHist", "双缓冲合成 HDR 历史"), EPassResourceKind::Texture2D, "全分辨率 RGBA16F ×2", 0, 16 * 1024 * 1024, true }
    };
}

FPassMemoryFootprint FLightingCompositePass::GetMemoryFootprint(const FIntPoint& ViewportSize) const
{
    const uint64 Pixels = static_cast<uint64>(ViewportSize.X) * static_cast<uint64>(ViewportSize.Y);
    FPassMemoryFootprint FP;
    FP.CpuPersistentBytes = 0;
    // Double-buffered CompositeHistory (RGBA16F x2) + SpecReflHistory (RGBA16F x2) + SpecReflDepthNormHistory (RGBA32F x2)
    FP.GpuPersistentBytes = Pixels * (8ull * 2ull + 8ull * 2ull + 16ull * 2ull);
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

    // M39-2 (PBR-03): Dynamic octahedral sky IBL prefilter + Split-Sum BRDF LUT + Specular Reflection pass (RayQuery / 3D SSR)
    FShaderCompileRequest SpecReq{ "/Features/LightingComposite/SpecularReflection.usf", "MainCS", EShaderFrequency::Compute };
    if (bHardwareRayQueryAvailable)
    {
        SpecReq.Defines.push_back({ "UNICORN_ENABLE_RAY_QUERY", "1" });
    }
    FShaderPermutationKey RTKey;
    RTKey.SetBool("USE_RAY_QUERY", bHardwareRayQueryAvailable);
    const auto SpecOut   = SCM.CompilePermutation(SpecReq, RTKey);
    const auto Sky0Out   = SCM.CompileShader({ "/Features/LightingComposite/SkyIBLPrefilter.usf", "PrefilterSkyMip0CS", EShaderFrequency::Compute });
    const auto SkyGGXOut = SCM.CompileShader({ "/Features/LightingComposite/SkyIBLPrefilter.usf", "PrefilterSkyGGXCS", EShaderFrequency::Compute });
    const auto LutOut    = SCM.CompileShader({ "/Features/LightingComposite/SkyIBLPrefilter.usf", "IntegrateBRDFLUTCS", EShaderFrequency::Compute });

    if (SpecOut.bSuccess)
    {
        SpecReflPSO = RHI.CreateComputePipelineState(
            RHI.CreateShader(EShaderFrequency::Compute, SpecOut.SpirvBytes, "MainCS", "SpecularReflection_CS"), "SpecularReflection_PSO");
    }
    const auto SpecSpOut = SCM.CompileShader({ "/Features/LightingComposite/SpecularSpatialReuse.usf", "SpecSpatialReuseCS", EShaderFrequency::Compute });
    if (SpecSpOut.bSuccess)
    {
        SpecSpatialReusePSO = RHI.CreateComputePipelineState(
            RHI.CreateShader(EShaderFrequency::Compute, SpecSpOut.SpirvBytes, "SpecSpatialReuseCS", "SpecSpatialReuse_CS"), "SpecSpatialReuse_PSO");
    }
    const auto SpecTempOut = SCM.CompileShader({ "/Features/LightingComposite/SpecReflTemporal.usf", "MainCS", EShaderFrequency::Compute });
    if (SpecTempOut.bSuccess)
    {
        SpecReflTemporalPSO = RHI.CreateComputePipelineState(
            RHI.CreateShader(EShaderFrequency::Compute, SpecTempOut.SpirvBytes, "MainCS", "SpecReflTemporal_CS"), "SpecReflTemporal_PSO");
    }
    if (Sky0Out.bSuccess && SkyGGXOut.bSuccess && LutOut.bSuccess)
    {
        SkyMip0PSO = RHI.CreateComputePipelineState(
            RHI.CreateShader(EShaderFrequency::Compute, Sky0Out.SpirvBytes, "PrefilterSkyMip0CS", "SkyIBLMip0_CS"), "SkyIBLMip0_PSO");
        SkyGGXPSO = RHI.CreateComputePipelineState(
            RHI.CreateShader(EShaderFrequency::Compute, SkyGGXOut.SpirvBytes, "PrefilterSkyGGXCS", "SkyIBLGGX_CS"), "SkyIBLGGX_PSO");
        BRDFLUTPSO = RHI.CreateComputePipelineState(
            RHI.CreateShader(EShaderFrequency::Compute, LutOut.SpirvBytes, "IntegrateBRDFLUTCS", "BRDFLUT_CS"), "BRDFLUT_PSO");

        FRHITextureDesc SkySrcDesc{};
        SkySrcDesc.Width = SkyIBLSize;
        SkySrcDesc.Height = SkyIBLSize;
        SkySrcDesc.Depth = 1;
        SkySrcDesc.MipLevels = 1;
        SkySrcDesc.Format = EPixelFormat::R16G16B16A16_SFLOAT;
        SkySrcDesc.Usage = ETextureUsageFlags::Sampled | ETextureUsageFlags::Storage;
        SkySrcDesc.DebugName = "SkyIBL_EnvMip0";
        SkyEnvMip0Tex = RHI.CreateTexture2D(SkySrcDesc);

        FRHITextureDesc SkyDesc{};
        SkyDesc.Width = SkyIBLSize;
        SkyDesc.Height = SkyIBLSize;
        SkyDesc.Depth = 1;
        SkyDesc.MipLevels = SkyIBLMipCount;
        SkyDesc.Format = EPixelFormat::R16G16B16A16_SFLOAT;
        SkyDesc.Usage = ETextureUsageFlags::Sampled | ETextureUsageFlags::Storage;
        SkyDesc.DebugName = "SkyIBL_OctPrefiltered";
        PrefilteredSkyTex = RHI.CreateTexture2D(SkyDesc);

        FRHITextureDesc LutDesc{};
        LutDesc.Width = BRDFLUTSize;
        LutDesc.Height = BRDFLUTSize;
        LutDesc.Depth = 1;
        LutDesc.MipLevels = 1;
        LutDesc.Format = EPixelFormat::R16G16_SFLOAT;
        LutDesc.Usage = ETextureUsageFlags::Sampled | ETextureUsageFlags::Storage;
        LutDesc.DebugName = "IBL_BRDFLUT";
        BRDFLUTTex = RHI.CreateTexture2D(LutDesc);
    }

    bBRDFLUTInitialized = false;
    bSkyIBLInitialized = false;
    CachedSunIntensity = -1.0f;

    for (uint32 i = 0; i < GMaxFramesInFlight; ++i)
    {
        UniformBuffers[i] = RHI.CreateBuffer({
            sizeof(FLightingCompositeUniformGPU), sizeof(FLightingCompositeUniformGPU),
            EBufferUsageFlags::StorageBuffer | EBufferUsageFlags::CpuVisible,
            FString("LightingComposite_Uniform_") + std::to_string(i)
        });
        SpecTemporalUniformBuffers[i] = RHI.CreateBuffer({
            sizeof(FSpecTemporalUniformGPU), sizeof(FSpecTemporalUniformGPU),
            EBufferUsageFlags::StorageBuffer | EBufferUsageFlags::CpuVisible,
            FString("SpecReSTIR_TemporalUniform_") + std::to_string(i)
        });
    }
    return LinearClampSampler && NearestClampSampler && CompositePSO && UniformBuffers[0];
}

void FLightingCompositePass::ResetHistoryResources()
{
    for (uint32 i = 0; i < 2; ++i)
    {
        SpecReflHistory[i].reset();
        SpecReflDepthNormHistory[i].reset();
        bSpecHistoryValid[i] = false;
    }
    SpecReservoirBuffer.reset();
    SpecSpatialReservoirBuffer.reset();
    SpecReservoirHistory[0].reset();
    SpecReservoirHistory[1].reset();
    SpecHistoryIdx = 0;
    CachedSpecSize = { 0, 0 };
}

void FLightingCompositePass::EnsureSpecHistoryResources(FDynamicRHI& RHI, uint32 W, uint32 H)
{
    if (SpecReflHistory[0] && SpecReflHistory[1] &&
        SpecReflDepthNormHistory[0] && SpecReflDepthNormHistory[1] &&
        CachedSpecSize.X == static_cast<int32>(W) &&
        CachedSpecSize.Y == static_cast<int32>(H))
    {
        return;
    }
    ResetHistoryResources();

    FRHITextureDesc ReflD;
    ReflD.Width = W; ReflD.Height = H; ReflD.Depth = 1; ReflD.MipLevels = 1;
    ReflD.Format = EPixelFormat::R16G16B16A16_SFLOAT;
    ReflD.Usage = ETextureUsageFlags::Storage | ETextureUsageFlags::Sampled;

    FRHITextureDesc DND = ReflD;
    DND.Format = EPixelFormat::R32G32B32A32_SFLOAT;

    for (uint32 i = 0; i < 2; ++i)
    {
        ReflD.DebugName = FString("SpecRefl_History_") + std::to_string(i);
        SpecReflHistory[i] = RHI.CreateTexture2D(ReflD);
        DND.DebugName = FString("SpecRefl_DepthNormHist_") + std::to_string(i);
        SpecReflDepthNormHistory[i] = RHI.CreateTexture2D(DND);
        bSpecHistoryValid[i] = false;
    }
    const uint64 SpecResBytes = static_cast<uint64>(W) * static_cast<uint64>(H) * sizeof(FSpecReSTIRHotReservoirGPU);
    SpecReservoirBuffer = RHI.CreateBuffer({
        SpecResBytes, sizeof(FSpecReSTIRHotReservoirGPU),
        EBufferUsageFlags::StorageBuffer, "SpecReSTIR_InitHotReservoir32B"
    });
    SpecSpatialReservoirBuffer = RHI.CreateBuffer({
        SpecResBytes, sizeof(FSpecReSTIRHotReservoirGPU),
        EBufferUsageFlags::StorageBuffer, "SpecReSTIR_SpatialHotReservoir32B"
    });
    for (uint32 i = 0; i < 2; ++i)
    {
        SpecReservoirHistory[i] = RHI.CreateBuffer({
            SpecResBytes, sizeof(FSpecReSTIRHotReservoirGPU),
            EBufferUsageFlags::StorageBuffer, FString("SpecReSTIR_TemporalHist32B_") + std::to_string(i)
        });
    }
    CachedSpecSize = { static_cast<int32>(W), static_cast<int32>(H) };
    SpecHistoryIdx = 0;
}

void FLightingCompositePass::Shutdown()
{
    ResetHistoryResources();
    for (uint32 i = 0; i < GMaxFramesInFlight; ++i)
    {
        UniformBuffers[i].reset();
        SpecTemporalUniformBuffers[i].reset();
    }
    BRDFLUTTex.reset();
    PrefilteredSkyTex.reset();
    SkyEnvMip0Tex.reset();
    BRDFLUTPSO.reset();
    SkyGGXPSO.reset();
    SkyMip0PSO.reset();
    SpecSpatialReusePSO.reset();
    SpecReflTemporalPSO.reset();
    SpecReflPSO.reset();
    CompositePSO.reset();
    NearestClampSampler.reset();
    LinearRepeatSampler.reset();
    LinearClampSampler.reset();
    bBRDFLUTInitialized = false;
    bSkyIBLInitialized = false;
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
    FRDGTextureHandle PrevCompositeHDR,
    const FScene* Scene,
    const FGPUScene* GPUScene,
    uint64 FrameIndex,
    bool bEnableSpecTemporal,
    FRHIBufferRef SharedSHARCUniformBuf,
    FRHIBufferRef SharedSHARCTableBuf)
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

    // 1. One-time Split-Sum BRDF LUT integration & dynamic octahedral sky prefilter update
    FRDGTextureHandle LutH;
    FRDGTextureHandle SkyH;
    if (BRDFLUTTex && BRDFLUTPSO)
    {
        LutH = Builder.RegisterExternalTexture("IBL_BRDFLUT", BRDFLUTTex,
            bBRDFLUTInitialized ? ERHIAccess::SRVCompute : ERHIAccess::Unknown);
        if (!bBRDFLUTInitialized)
        {
            Builder.AddPass("IBL_IntegrateBRDFLUT", {}, { { LutH, ERHIAccess::UAVCompute } },
                [this, LutH](FRDGPassExecuteContext& Ctx)
            {
                auto& Cmd = Ctx.RHICmdList;
                Cmd.SetComputePipeline(BRDFLUTPSO);
                FSkyIBLPrefilterPC PC{};
                PC.DstMipUavIdx = Ctx.GetTexture(LutH)->GetBindlessUAVIndex();
                PC.DstSize = BRDFLUTSize;
                Cmd.SetPushConstants(&PC, sizeof(PC));
                Cmd.Dispatch((BRDFLUTSize + 7u) / 8u, (BRDFLUTSize + 7u) / 8u, 1u);
            });
            bBRDFLUTInitialized = true;
        }
        Builder.QueueTextureExtraction(LutH, ERHIAccess::SRVCompute);
    }

    if (PrefilteredSkyTex && SkyMip0PSO && SkyGGXPSO)
    {
        const FVector SunDir = Scene
            ? (-Scene->DirectionalLight.Direction).GetSafeNormal()
            : FVector(0.35f, -0.45f, 0.82f).GetSafeNormal();
        const float SunInt = Scene ? Scene->DirectionalLight.Intensity : 1.5f;
        const FVector SunCol = Scene
            ? FVector(Scene->DirectionalLight.Color.X, Scene->DirectionalLight.Color.Y, Scene->DirectionalLight.Color.Z)
            : FVector(1.0f, 0.96f, 0.90f);
        const bool bNeedSkyUpdate = !bSkyIBLInitialized ||
            std::abs(SunInt - CachedSunIntensity) > 1e-3f ||
            FVector::DotProduct(SunDir, CachedSunDir) < 0.9995f;

        SkyH = Builder.RegisterExternalTexture("SkyIBL_OctPrefiltered", PrefilteredSkyTex,
            bSkyIBLInitialized ? ERHIAccess::SRVCompute : ERHIAccess::Unknown);
        if (bNeedSkyUpdate && SkyEnvMip0Tex)
        {
            CachedSunDir = SunDir;
            CachedSunIntensity = SunInt;
            FRDGTextureHandle SkySrcH = Builder.RegisterExternalTexture("SkyIBL_EnvMip0", SkyEnvMip0Tex,
                bSkyIBLInitialized ? ERHIAccess::SRVCompute : ERHIAccess::Unknown);
            Builder.AddPass("IBL_GenerateSkyMip0", {}, { { SkySrcH, ERHIAccess::UAVCompute } },
                [this, SkySrcH, SunDir, SunCol, SunInt](FRDGPassExecuteContext& Ctx)
            {
                auto& Cmd = Ctx.RHICmdList;
                auto SrcTex = Ctx.GetTexture(SkySrcH);
                Cmd.SetComputePipeline(SkyMip0PSO);
                FSkyIBLPrefilterPC PC{};
                PC.DstMipUavIdx = SrcTex->GetMipBindlessUAVIndex(0);
                PC.DstSize = SkyIBLSize;
                PC.SunDirX = SunDir.X; PC.SunDirY = SunDir.Y; PC.SunDirZ = SunDir.Z;
                PC.SunIntensity = SunInt;
                PC.SunColR = SunCol.X; PC.SunColG = SunCol.Y; PC.SunColB = SunCol.Z;
                PC.LinearSamplerIdx = LinearClampSampler->GetBindlessIndex();
                Cmd.SetPushConstants(&PC, sizeof(PC));
                Cmd.Dispatch((SkyIBLSize + 7u) / 8u, (SkyIBLSize + 7u) / 8u, 1u);
            });
            Builder.AddPass("IBL_PrefilterSkyGGX",
                { { SkySrcH, ERHIAccess::SRVCompute } },
                { { SkyH, ERHIAccess::UAVCompute } },
                [this, SkySrcH, SkyH](FRDGPassExecuteContext& Ctx)
            {
                auto& Cmd = Ctx.RHICmdList;
                auto SrcTex = Ctx.GetTexture(SkySrcH);
                auto DstTex = Ctx.GetTexture(SkyH);
                Cmd.SetComputePipeline(SkyGGXPSO);
                FSkyIBLPrefilterPC PC{};
                PC.SrcMipIdx = SrcTex->GetBindlessIndex();
                PC.LinearSamplerIdx = LinearClampSampler->GetBindlessIndex();
                uint32 MipSize = SkyIBLSize;
                for (uint32 m = 0u; m < SkyIBLMipCount; ++m)
                {
                    PC.DstMipUavIdx = DstTex->GetMipBindlessUAVIndex(m);
                    PC.DstSize = MipSize;
                    PC.Roughness = static_cast<float>(m) / static_cast<float>(SkyIBLMipCount - 1u);
                    Cmd.SetPushConstants(&PC, sizeof(PC));
                    Cmd.Dispatch((MipSize + 7u) / 8u, (MipSize + 7u) / 8u, 1u);
                    MipSize = std::max(1u, MipSize / 2u);
                }
            });
            Builder.QueueTextureExtraction(SkySrcH, ERHIAccess::SRVCompute);
            bSkyIBLInitialized = true;
        }
        Builder.QueueTextureExtraction(SkyH, ERHIAccess::SRVCompute);
    }

    // 2. Independent Glossy Specular Reflection Pass (SSR + Prefiltered Sky IBL)
    FRDGTextureHandle SpecReflH;
    const bool bRunSpecRefl = SpecReflPSO && LutH.IsValid();
    if (bRunSpecRefl)
    {
        SpecReflH = Builder.CreateTexture("SpecularReflectionHDR",
            { W, H, 1, 1, EPixelFormat::R16G16B16A16_SFLOAT, ETextureUsageFlags::Sampled | ETextureUsageFlags::Storage });
        TArray<FRDGTextureUsage> SpecReads = {
            { GBuffer.GBufferA,   ERHIAccess::SRVCompute },
            { GBuffer.GBufferB,   ERHIAccess::SRVCompute },
            { GBuffer.SceneDepth, ERHIAccess::SRVCompute }
        };
        const bool bHasPrev = PrevCompositeHDR.IsValid();
        const bool bHasSky = SkyH.IsValid();
        if (bHasPrev) SpecReads.push_back({ PrevCompositeHDR, ERHIAccess::SRVCompute });
        if (bHasSky)  SpecReads.push_back({ SkyH, ERHIAccess::SRVCompute });

        if (GDynamicRHI) EnsureSpecHistoryResources(*GDynamicRHI, W, H);
        FRDGBufferHandle SpecResH;
        if (SpecReservoirBuffer)
        {
            SpecResH = Builder.RegisterExternalBuffer("SpecReSTIR_HotReservoir32B", SpecReservoirBuffer, ERHIAccess::UAVCompute);
            Builder.QueueBufferExtraction(SpecResH, ERHIAccess::SRVCompute);
        }
        TArray<FRDGBufferUsage> SpecBufWrites;
        if (SpecResH.IsValid()) SpecBufWrites.push_back({ SpecResH, ERHIAccess::UAVCompute });

        Builder.AddPass("SpecularReflectionPass", SpecReads, { { SpecReflH, ERHIAccess::UAVCompute } },
            {}, SpecBufWrites,
            [this, ActiveUB, U, GBuffer, PrevCompositeHDR, SkyH, SpecReflH, W, H, SkyIBLScale, bHasPrev, bHasSky, bEnableSpecTemporal, SharedSHARCUniformBuf, SharedSHARCTableBuf](FRDGPassExecuteContext& Ctx)
        {
            auto& Cmd = Ctx.RHICmdList;
            if (ActiveUB)
            {
                Cmd.UpdateBuffer(ActiveUB, &U, sizeof(U));
            }
            Cmd.SetComputePipeline(SpecReflPSO);
            FSpecularReflectionPC SPC{};
            SPC.GBufferAIdx       = Ctx.GetTexture(GBuffer.GBufferA)->GetBindlessIndex();
            SPC.GBufferBIdx       = Ctx.GetTexture(GBuffer.GBufferB)->GetBindlessIndex();
            SPC.DepthIdx          = Ctx.GetTexture(GBuffer.SceneDepth)->GetBindlessIndex();
            SPC.PrevHDRIdx        = bHasPrev ? Ctx.GetTexture(PrevCompositeHDR)->GetBindlessIndex() : SPC.GBufferAIdx;
            SPC.PrefilteredSkyIdx = bHasSky ? Ctx.GetTexture(SkyH)->GetBindlessIndex() : SPC.GBufferAIdx;
            SPC.OutReflUavIdx     = Ctx.GetTexture(SpecReflH)->GetBindlessUAVIndex();
            SPC.LinearSamplerIdx  = LinearClampSampler->GetBindlessIndex();
            SPC.NearestSamplerIdx = NearestClampSampler->GetBindlessIndex();
            SPC.ViewportWidth     = W;
            SPC.ViewportHeight    = H;
            SPC.UniformBufIdx     = ActiveUB ? ActiveUB->GetBindlessIndex() : 0xFFFFFFFFu;
            SPC.SkyMipCount       = SkyIBLMipCount;
            SPC.bHasPrevHDR       = bHasPrev ? 1u : 0u;
            SPC.bHasSkyIBL        = bHasSky ? 1u : 0u;
            SPC.SkyIBLScale       = SkyIBLScale;
            SPC.Pad0                   = (bEnableSpecTemporal && SpecReflTemporalPSO && GBuffer.MotionVector.IsValid()) ? 1u : 0u;
            SPC.SHARCUniformBufIdx     = SharedSHARCUniformBuf ? SharedSHARCUniformBuf->GetBindlessIndex() : UINT32_MAX;
            SPC.SHARCTableBufIdx       = SharedSHARCTableBuf   ? SharedSHARCTableBuf->GetBindlessIndex()   : UINT32_MAX;
            SPC.OutSpecReservoirBufIdx = SpecReservoirBuffer   ? SpecReservoirBuffer->GetBindlessIndex()   : UINT32_MAX;
            SPC.PadSpec                = 0u;
            Cmd.SetPushConstants(&SPC, sizeof(SPC));
            Cmd.Dispatch((W + 7u) / 8u, (H + 7u) / 8u, 1u);
        });

        // 2a. K=2 GGX Half-Vector Jacobian Specular ReSTIR Spatial Reuse (Roughness in [0.08, 0.65])
        FRDGBufferHandle SpatialSpecResH = SpecResH;
        FRHIBufferRef ActivePostSpatialResBuf = SpecReservoirBuffer;
        if (SpecSpatialReusePSO && SpecResH.IsValid() && SpecReservoirBuffer && SpecSpatialReservoirBuffer)
        {
            SpatialSpecResH = Builder.RegisterExternalBuffer("SpecReSTIR_SpatialHotReservoir32B", SpecSpatialReservoirBuffer, ERHIAccess::UAVCompute);
            Builder.QueueBufferExtraction(SpatialSpecResH, ERHIAccess::SRVCompute);
            ActivePostSpatialResBuf = SpecSpatialReservoirBuffer;

            FRDGTextureHandle SpatialSpecH = Builder.CreateTexture("SpecularReSTIRSpatialHDR",
                { W, H, 1, 1, EPixelFormat::R16G16B16A16_SFLOAT, ETextureUsageFlags::Sampled | ETextureUsageFlags::Storage });
            Builder.AddPass(
                "SpecularReSTIRSpatialPass",
                {
                    { SpecReflH,          ERHIAccess::SRVCompute },
                    { GBuffer.SceneDepth, ERHIAccess::SRVCompute },
                    { GBuffer.GBufferB,   ERHIAccess::SRVCompute }
                },
                { { SpatialSpecH, ERHIAccess::UAVCompute } },
                { { SpecResH, ERHIAccess::SRVCompute } },
                { { SpatialSpecResH, ERHIAccess::UAVCompute } },
                [this, ActiveUB, SpecReflH, GBuffer, SpatialSpecH, W, H](FRDGPassExecuteContext& Ctx)
                {
                    auto& Cmd = Ctx.RHICmdList;
                    Cmd.SetComputePipeline(SpecSpatialReusePSO);
                    FSpecSpatialReusePC RSPC{};
                    RSPC.UniformBufIdx          = ActiveUB ? ActiveUB->GetBindlessIndex() : UINT32_MAX;
                    RSPC.SpecReservoirBufIdx    = SpecReservoirBuffer->GetBindlessIndex();
                    RSPC.InReflTexIdx           = Ctx.GetTexture(SpecReflH)->GetBindlessIndex();
                    RSPC.DepthIdx               = Ctx.GetTexture(GBuffer.SceneDepth)->GetBindlessIndex();
                    RSPC.GBufferBIdx            = Ctx.GetTexture(GBuffer.GBufferB)->GetBindlessIndex();
                    RSPC.OutReflUavIdx          = Ctx.GetTexture(SpatialSpecH)->GetBindlessUAVIndex();
                    RSPC.ViewportWidth          = W;
                    RSPC.ViewportHeight         = H;
                    RSPC.OutSpecReservoirUavIdx = SpecSpatialReservoirBuffer->GetBindlessIndex();
                    Cmd.SetPushConstants(&RSPC, sizeof(RSPC));
                    Cmd.Dispatch((W + 7u) / 8u, (H + 7u) / 8u, 1u);
                });
            SpecReflH = SpatialSpecH;
        }

        // 2b. Curvature-Adaptive Dual-MV Virtual Hit-Point Temporal Reuse + Cross-Frame 32B Specular Reservoir Reuse
        if (bEnableSpecTemporal && SpecReflTemporalPSO && GDynamicRHI && GBuffer.MotionVector.IsValid())
        {
            EnsureSpecHistoryResources(*GDynamicRHI, W, H);
            const uint32 PrevIdx = SpecHistoryIdx;
            const uint32 CurrIdx = 1u - SpecHistoryIdx;
            const bool bHasPrevHist = bSpecHistoryValid[PrevIdx] && SpecReflHistory[PrevIdx] && SpecReflDepthNormHistory[PrevIdx];
            if (SpecReflHistory[CurrIdx] && SpecReflDepthNormHistory[CurrIdx])
            {
                FRDGTextureHandle PrevReflH;
                FRDGTextureHandle PrevDNH;
                if (bHasPrevHist)
                {
                    PrevReflH = Builder.RegisterExternalTexture("SpecReflHist_Prev", SpecReflHistory[PrevIdx], ERHIAccess::SRVCompute);
                    PrevDNH   = Builder.RegisterExternalTexture("SpecReflDNHist_Prev", SpecReflDepthNormHistory[PrevIdx], ERHIAccess::SRVCompute);
                }
                FRDGTextureHandle CurrReflH = Builder.RegisterExternalTexture(
                    "SpecReflHist_Curr", SpecReflHistory[CurrIdx],
                    bSpecHistoryValid[CurrIdx] ? ERHIAccess::SRVCompute : ERHIAccess::Unknown);
                FRDGTextureHandle CurrDNH = Builder.RegisterExternalTexture(
                    "SpecReflDNHist_Curr", SpecReflDepthNormHistory[CurrIdx],
                    bSpecHistoryValid[CurrIdx] ? ERHIAccess::SRVCompute : ERHIAccess::Unknown);
                Builder.QueueTextureExtraction(CurrReflH, ERHIAccess::SRVCompute);
                Builder.QueueTextureExtraction(CurrDNH, ERHIAccess::SRVCompute);
                bSpecHistoryValid[CurrIdx] = true;
                SpecHistoryIdx = CurrIdx;

                TArray<FRDGTextureUsage> TReads = {
                    { SpecReflH,            ERHIAccess::SRVCompute },
                    { GBuffer.MotionVector, ERHIAccess::SRVCompute },
                    { GBuffer.SceneDepth,   ERHIAccess::SRVCompute },
                    { GBuffer.GBufferB,     ERHIAccess::SRVCompute }
                };
                if (bHasPrevHist)
                {
                    TReads.push_back({ PrevReflH, ERHIAccess::SRVCompute });
                    TReads.push_back({ PrevDNH,   ERHIAccess::SRVCompute });
                }

                TArray<FRDGBufferUsage> TBufReads;
                TArray<FRDGBufferUsage> TBufWrites;
                FRHIBufferRef PrevSpecResBuf = SpecReservoirHistory[PrevIdx];
                FRHIBufferRef OutSpecResBuf  = SpecReservoirHistory[CurrIdx];
                if (SpatialSpecResH.IsValid())
                {
                    TBufReads.push_back({ SpatialSpecResH, ERHIAccess::SRVCompute });
                }
                if (bHasPrevHist && PrevSpecResBuf)
                {
                    FRDGBufferHandle PrevSpecResH = Builder.RegisterExternalBuffer("SpecReSTIR_PrevHist32B", PrevSpecResBuf, ERHIAccess::SRVCompute);
                    TBufReads.push_back({ PrevSpecResH, ERHIAccess::SRVCompute });
                }
                if (OutSpecResBuf)
                {
                    FRDGBufferHandle OutSpecResH = Builder.RegisterExternalBuffer("SpecReSTIR_CurrHist32B", OutSpecResBuf, ERHIAccess::UAVCompute);
                    Builder.QueueBufferExtraction(OutSpecResH, ERHIAccess::SRVCompute);
                    TBufWrites.push_back({ OutSpecResH, ERHIAccess::UAVCompute });
                }

                FRHIBufferRef SpecTempUBuf = SpecTemporalUniformBuffers[Slot];
                FSpecTemporalUniformGPU STU{};
                STU.InvViewProj.StoreFrom(View.InvViewProjMatrixUnjittered);
                STU.PrevViewProj.StoreFrom(View.PrevViewProjMatrixUnjittered);
                STU.CameraPos = { View.CameraPosition.X, View.CameraPosition.Y, View.CameraPosition.Z };
                STU.NearZ     = View.NearZ;

                const float NearZVal = View.NearZ;
                Builder.AddPass("SpecReflTemporalPass", TReads,
                    { { CurrReflH, ERHIAccess::UAVCompute }, { CurrDNH, ERHIAccess::UAVCompute } },
                    TBufReads, TBufWrites,
                    [this, SpecTempUBuf, STU, ActivePostSpatialResBuf, PrevSpecResBuf, OutSpecResBuf, SpecReflH, PrevReflH, PrevDNH, CurrReflH, CurrDNH, GBuffer, W, H, bHasPrevHist, NearZVal](FRDGPassExecuteContext& Ctx)
                {
                    auto& Cmd = Ctx.RHICmdList;
                    if (SpecTempUBuf)
                    {
                        Cmd.UpdateBuffer(SpecTempUBuf, &STU, sizeof(STU));
                    }
                    const uint32 RawIdx = Ctx.GetTexture(SpecReflH)->GetBindlessIndex();
                    FSpecReflTemporalPC TPC{};
                    TPC.CurrReflIdx          = RawIdx;
                    TPC.PrevReflIdx          = bHasPrevHist ? Ctx.GetTexture(PrevReflH)->GetBindlessIndex() : RawIdx;
                    TPC.MotionVecIdx         = Ctx.GetTexture(GBuffer.MotionVector)->GetBindlessIndex();
                    TPC.DepthIdx             = Ctx.GetTexture(GBuffer.SceneDepth)->GetBindlessIndex();
                    TPC.GBufferBIdx          = Ctx.GetTexture(GBuffer.GBufferB)->GetBindlessIndex();
                    TPC.PrevDepthNormIdx     = bHasPrevHist ? Ctx.GetTexture(PrevDNH)->GetBindlessIndex() : RawIdx;
                    TPC.OutReflUavIdx        = Ctx.GetTexture(CurrReflH)->GetBindlessUAVIndex();
                    TPC.OutDepthNormUavIdx   = Ctx.GetTexture(CurrDNH)->GetBindlessUAVIndex();
                    TPC.LinearSamplerIdx     = LinearClampSampler->GetBindlessIndex();
                    TPC.ViewportWidth        = W;
                    TPC.ViewportHeight       = H;
                    TPC.bHasHistory          = bHasPrevHist ? 1u : 0u;
                    TPC.NearZ                = NearZVal;
                    TPC.SpecTempUniformBufIdx= SpecTempUBuf ? SpecTempUBuf->GetBindlessIndex() : UINT32_MAX;
                    TPC.CurrSpecResBufIdx    = ActivePostSpatialResBuf ? ActivePostSpatialResBuf->GetBindlessIndex() : UINT32_MAX;
                    TPC.PrevSpecResBufIdx    = (bHasPrevHist && PrevSpecResBuf) ? PrevSpecResBuf->GetBindlessIndex() : UINT32_MAX;
                    TPC.OutSpecResUavIdx     = OutSpecResBuf ? OutSpecResBuf->GetBindlessIndex() : UINT32_MAX;

                    Cmd.SetComputePipeline(SpecReflTemporalPSO);
                    Cmd.SetPushConstants(&TPC, sizeof(TPC));
                    Cmd.Dispatch((W + 7u) / 8u, (H + 7u) / 8u, 1u);
                });

                SpecReflH = CurrReflH;
            }
        }
    }

    TArray<FRDGTextureUsage> Reads = {
        { DirectHDR,          ERHIAccess::SRVCompute },
        { GBuffer.GBufferA,   ERHIAccess::SRVCompute },
        { GBuffer.GBufferB,   ERHIAccess::SRVCompute },
        { GBuffer.GBufferC,   ERHIAccess::SRVCompute },
        { GBuffer.SceneDepth, ERHIAccess::SRVCompute }
    };
    const bool bHasSSGI = SSGIIrradiance.IsValid();
    const bool bHasDDGI = DDGIIrradiance.IsValid();
    if (bHasSSGI) Reads.push_back({ SSGIIrradiance, ERHIAccess::SRVCompute });
    if (bHasDDGI) Reads.push_back({ DDGIIrradiance, ERHIAccess::SRVCompute });
    if (bRunSpecRefl)
    {
        Reads.push_back({ SpecReflH, ERHIAccess::SRVCompute });
        Reads.push_back({ LutH, ERHIAccess::SRVCompute });
    }

    Builder.AddPass("LightingCompositePass", Reads, { { OutputCompositeHDR, ERHIAccess::UAVCompute } },
        [this, ActiveUB, U, DirectHDR, GBuffer, SSGIIrradiance, DDGIIrradiance, SpecReflH, LutH, OutputCompositeHDR, W, H, Mode, GIIntensity, SkyIBLScale, bHasSSGI, bHasDDGI, bRunSpecRefl](FRDGPassExecuteContext& Ctx)
    {
        auto& Cmd = Ctx.RHICmdList;
        if (ActiveUB && !bRunSpecRefl)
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
        PC.SpecReflIdx       = bRunSpecRefl ? Ctx.GetTexture(SpecReflH)->GetBindlessIndex() : DirectIdx;
        PC.BRDFLUTIdx        = bRunSpecRefl ? Ctx.GetTexture(LutH)->GetBindlessIndex() : DirectIdx;
        PC.bHasSpecRefl      = bRunSpecRefl ? 1u : 0u;
        PC.PadRefl           = 0u;
        Cmd.SetPushConstants(&PC, sizeof(PC));
        Cmd.Dispatch((W + 7u) / 8u, (H + 7u) / 8u, 1u);
    });
}
