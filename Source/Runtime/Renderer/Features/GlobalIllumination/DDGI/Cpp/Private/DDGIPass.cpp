#include "DDGIPass.h"
#include "DynamicRHI.h"
#include "ShaderCompiler.h"
#include "SharedGpuTypes.h"

namespace
{
    struct FDDGIRayTracePC
    {
        uint32 VolumeBufIdx;
        uint32 RayRadianceBufIdx;
        uint32 PrevIrrAtlasIdx;
        uint32 PrevVisAtlasIdx;
        uint32 LinearSamplerIdx;
    };

    struct FDDGIUpdatePC
    {
        uint32 VolumeBufIdx;
        uint32 RayRadianceBufIdx;
        uint32 PrevAtlasIdx;
        uint32 OutAtlasUavIdx;
        uint32 LinearSamplerIdx;
        uint32 Pad0;
        uint32 Pad1;
        uint32 Pad2;
    };

    struct FDDGIEvaluatePC
    {
        uint32 VolumeBufIdx;
        uint32 IrrAtlasIdx;
        uint32 VisAtlasIdx;
        uint32 GBufferBIdx;
        uint32 DepthIdx;
        uint32 LinearSamplerIdx;
        uint32 NearestSamplerIdx;
        uint32 OutIrrUavIdx;
    };

    // Build deterministic per-frame 3D orthonormal rotation basis via Rodrigues/angle mixing
    void ComputeRandomBasis(uint32 FrameIdx, UNICORN_FLOAT3& Out0, UNICORN_FLOAT3& Out1, UNICORN_FLOAT3& Out2)
    {
        const float A = std::fmod(static_cast<float>(FrameIdx) * 1.6180339887f, 1.0f) * 2.0f * UNICORN_PI;
        const float B = std::fmod(static_cast<float>(FrameIdx) * 2.7182818284f, 1.0f) * 2.0f * UNICORN_PI;
        const float Ca = std::cos(A), Sa = std::sin(A);
        const float Cb = std::cos(B), Sb = std::sin(B);

        const FVector R0 = FVector(Ca * Cb, Sa, -Ca * Sb).GetSafeNormal();
        const FVector R1 = FVector(-Sa * Cb, Ca, Sa * Sb).GetSafeNormal();
        const FVector R2 = FVector::CrossProduct(R0, R1).GetSafeNormal();
        Out0 = { R0.X, R0.Y, R0.Z };
        Out1 = { R1.X, R1.Y, R1.Z };
        Out2 = { R2.X, R2.Y, R2.Z };
    }
}

FDDGIPass::FDDGIPass()
{
    Desc.TypeName = "DDGIPass";
    Desc.StageId = "GlobalIllumination";
    Desc.DisplayName = LOCTEXT("Pass_DDGI", "全局光照: 动态探针 GI (DDGI)");
    Desc.Category = LOCTEXT("Cat_GI", "全局光照");
    Desc.BriefDescription = LOCTEXT("Pass_DDGI_Brief",
        "16×8×16 (2,048 个) 八面体探针体积，提供无屏幕边缘漏光的漫反射多弹射间接光与 Chebyshev 可见性防漏光测试。无 VK_KHR_ray_query 设备自动降级为 32×16×32 表面体素缓存回退路径。");
    Desc.Inputs = {
        { "SceneDepth",  LOCTEXT("Pin_Depth", "场景深度 (D32F)"),         LOCTEXT("Pin_Depth_D", "反向 Z 深度"), EPassPinDirection::Input, EPassResourceKind::Texture2D, EPixelFormat::D32_SFLOAT },
        { "GBuffer_NormalRoughness", LOCTEXT("Pin_GBuffer_NormalRoughness", "法线/粗糙度/清漆 (NormalRoughness)"), LOCTEXT("Pin_GBB_D", "八面体法线与粗糙度"), EPassPinDirection::Input, EPassResourceKind::Texture2D, EPixelFormat::R16G16B16A16_UNORM },
        { "ShadowAtlas", LOCTEXT("Pin_ShadowAtlas", "CSM 阴影图集"),      LOCTEXT("Pin_ShadowAtlas_D", "可选太阳可见性"), EPassPinDirection::Input, EPassResourceKind::Texture2D, EPixelFormat::D32_SFLOAT }
    };
    Desc.Outputs = {
        { "DDGIIrradiance", LOCTEXT("Pin_DDGI", "DDGI 间接辐照度"),    LOCTEXT("Pin_DDGI_D", "全分辨率漫反射间接光"), EPassPinDirection::Output, EPassResourceKind::Texture2D, EPixelFormat::R16G16B16A16_SFLOAT },
        { "DDGIAtlas",      LOCTEXT("Pin_DDGIAtlas", "DDGI 探针图集"), LOCTEXT("Pin_DDGIAtlas_D", "640×320 八面体辐照度图集"), EPassPinDirection::Output, EPassResourceKind::Texture2D, EPixelFormat::R16G16B16A16_SFLOAT }
    };
    Desc.PrivateResources = {
        { "IrradianceAtlas[2]", LOCTEXT("Res_DDGI_Irr", "乒乓辐照度图集"), EPassResourceKind::Texture2D, "640×320 RGBA16F ×2", 0, IrrAtlasW * IrrAtlasH * 8ull * 2ull, true },
        { "VisibilityAtlas[2]", LOCTEXT("Res_DDGI_Vis", "乒乓可见性图集"), EPassResourceKind::Texture2D, "1152×576 RG32F ×2",  0, VisAtlasW * VisAtlasH * 8ull * 2ull, true },
        { "RayRadianceBuffer",  LOCTEXT("Res_DDGI_Ray", "探针射线结果缓冲"), EPassResourceKind::Buffer, "2048×64×16B SSBO", 0, TotalProbes * RaysPerProbe * 16ull, true }
    };
}

FPassMemoryFootprint FDDGIPass::GetMemoryFootprint(const FIntPoint& ViewportSize) const
{
    const uint64 Pixels = static_cast<uint64>(ViewportSize.X) * static_cast<uint64>(ViewportSize.Y);
    FPassMemoryFootprint FP;
    FP.CpuPersistentBytes = 0;
    FP.GpuPersistentBytes =
        static_cast<uint64>(IrrAtlasW) * IrrAtlasH * 8ull * 2ull +
        static_cast<uint64>(VisAtlasW) * VisAtlasH * 8ull * 2ull +
        TotalProbes * 16ull +
        TotalProbes * RaysPerProbe * 16ull +
        GMaxFramesInFlight * (sizeof(FDDGIVolumeUniformGPU) + MaxDDGIPointLights * sizeof(FDDGIPointLightGPU));
    FP.GpuTransientEstBytes = Pixels * 8ull; // Full-res DDGIIrradiance RGBA16F
    return FP;
}

bool FDDGIPass::Initialize(FDynamicRHI& RHI)
{
    bHardwareRayQueryAvailable = RHI.GetCapabilities().bRayQuery;
    UNICORN_LOG(LogRDG, Display, "DDGI 路径初始化: %s (Probes=%ux%ux%u=%u, Rays/Probe=%u)",
        bHardwareRayQueryAvailable ? "VK_KHR_ray_query 硬件光追" : "32x16x32 表面体素缓存回退",
        ProbeCountX, ProbeCountY, ProbeCountZ, TotalProbes, RaysPerProbe);

    LinearClampSampler  = RHI.CreateSampler({ ESamplerFilter::Linear,  ESamplerAddressMode::ClampToEdge, 1.0f });
    LinearRepeatSampler = RHI.CreateSampler({ ESamplerFilter::Linear,  ESamplerAddressMode::Repeat,      4.0f });
    NearestClampSampler = RHI.CreateSampler({ ESamplerFilter::Nearest, ESamplerAddressMode::ClampToEdge, 1.0f });

    auto& SCM = FShaderCompilerManager::Get();
    FShaderCompileRequest TraceReq{ "/Features/GlobalIllumination/DDGI/DDGIRayTrace.usf", "MainCS", EShaderFrequency::Compute };
    if (bHardwareRayQueryAvailable)
    {
        TraceReq.Defines.push_back({ "UNICORN_ENABLE_RAY_QUERY", "1" });
    }
    const auto TraceOut = SCM.CompileShader(TraceReq);
    const auto IrrOut   = SCM.CompileShader({ "/Features/GlobalIllumination/DDGI/DDGIUpdateIrradiance.usf",   "MainCS", EShaderFrequency::Compute });
    const auto VisOut   = SCM.CompileShader({ "/Features/GlobalIllumination/DDGI/DDGIUpdateVisibility.usf",   "MainCS", EShaderFrequency::Compute });
    const auto EvalOut  = SCM.CompileShader({ "/Features/GlobalIllumination/DDGI/DDGIEvaluate.usf",           "MainCS", EShaderFrequency::Compute });
    if (!TraceOut.bSuccess || !IrrOut.bSuccess || !VisOut.bSuccess || !EvalOut.bSuccess)
    {
        return false;
    }

    RayTracePSO = RHI.CreateComputePipelineState(
        RHI.CreateShader(EShaderFrequency::Compute, TraceOut.SpirvBytes, "MainCS", "DDGI_RayTrace_CS"), "DDGI_RayTrace_PSO");
    UpdateIrradiancePSO = RHI.CreateComputePipelineState(
        RHI.CreateShader(EShaderFrequency::Compute, IrrOut.SpirvBytes,   "MainCS", "DDGI_UpdateIrr_CS"), "DDGI_UpdateIrr_PSO");
    UpdateVisibilityPSO = RHI.CreateComputePipelineState(
        RHI.CreateShader(EShaderFrequency::Compute, VisOut.SpirvBytes,   "MainCS", "DDGI_UpdateVis_CS"), "DDGI_UpdateVis_PSO");
    EvaluatePSO = RHI.CreateComputePipelineState(
        RHI.CreateShader(EShaderFrequency::Compute, EvalOut.SpirvBytes,  "MainCS", "DDGI_Evaluate_CS"),  "DDGI_Evaluate_PSO");

    for (uint32 i = 0; i < 2; ++i)
    {
        FRHITextureDesc IrrDesc;
        IrrDesc.Width = IrrAtlasW;
        IrrDesc.Height = IrrAtlasH;
        IrrDesc.Depth = 1;
        IrrDesc.MipLevels = 1;
        IrrDesc.Format = EPixelFormat::R16G16B16A16_SFLOAT;
        IrrDesc.Usage = ETextureUsageFlags::Sampled | ETextureUsageFlags::Storage;
        IrrDesc.DebugName = FString("DDGI_IrradianceAtlas_") + std::to_string(i);
        IrradianceAtlas[i] = RHI.CreateTexture2D(IrrDesc);

        FRHITextureDesc VisDesc = IrrDesc;
        VisDesc.Width = VisAtlasW;
        VisDesc.Height = VisAtlasH;
        VisDesc.Format = EPixelFormat::R32G32_SFLOAT;
        VisDesc.DebugName = FString("DDGI_VisibilityAtlas_") + std::to_string(i);
        VisibilityAtlas[i] = RHI.CreateTexture2D(VisDesc);
        bAtlasInitialized[i] = false;
    }

    RayRadianceBuffer = RHI.CreateBuffer(
        { TotalProbes * RaysPerProbe * 16ull, 16, EBufferUsageFlags::StorageBuffer, "DDGI_RayRadiance" });

    for (uint32 i = 0; i < GMaxFramesInFlight; ++i)
    {
        VolumeUniformBuffers[i] = RHI.CreateBuffer(
            { sizeof(FDDGIVolumeUniformGPU), sizeof(FDDGIVolumeUniformGPU),
              EBufferUsageFlags::StorageBuffer | EBufferUsageFlags::CpuVisible,
              FString("DDGI_VolumeUniform_") + std::to_string(i) });
        PointLightBuffers[i] = RHI.CreateBuffer(
            { MaxDDGIPointLights * sizeof(FDDGIPointLightGPU), sizeof(FDDGIPointLightGPU),
              EBufferUsageFlags::StorageBuffer | EBufferUsageFlags::CpuVisible,
              FString("DDGI_PointLights_") + std::to_string(i) });
    }

    return LinearClampSampler && LinearRepeatSampler && NearestClampSampler &&
           RayTracePSO && UpdateIrradiancePSO && UpdateVisibilityPSO && EvaluatePSO &&
           IrradianceAtlas[0] && IrradianceAtlas[1] && VisibilityAtlas[0] && VisibilityAtlas[1] &&
           RayRadianceBuffer && VolumeUniformBuffers[0] && PointLightBuffers[0];
}

void FDDGIPass::Shutdown()
{
    for (uint32 i = 0; i < GMaxFramesInFlight; ++i)
    {
        VolumeUniformBuffers[i].reset();
        PointLightBuffers[i].reset();
    }
    RayRadianceBuffer.reset();
    for (uint32 i = 0; i < 2; ++i)
    {
        IrradianceAtlas[i].reset();
        VisibilityAtlas[i].reset();
        bAtlasInitialized[i] = false;
    }
    EvaluatePSO.reset();
    UpdateVisibilityPSO.reset();
    UpdateIrradiancePSO.reset();
    RayTracePSO.reset();
    NearestClampSampler.reset();
    LinearRepeatSampler.reset();
    LinearClampSampler.reset();
    AtlasReadIdx = 0;
    bHasPrevAtlas = false;
}

FRDGTextureHandle FDDGIPass::AddToRDG(
    FRDGBuilder& Builder,
    const FGBufferTargets& GBuffer,
    const FScene& Scene,
    const FSceneView& View,
    const FCascadedShadowData* ShadowData,
    const FBox& SceneBounds,
    FRDGTextureHandle* OutIrradianceAtlas,
    uint64 FrameIndex,
    const FGPUScene* GPUScene)
{
    const uint32 W = static_cast<uint32>(std::max(1, View.ViewportSize.X));
    const uint32 H = static_cast<uint32>(std::max(1, View.ViewportSize.Y));

    FRDGTextureHandle OutDDGI = Builder.CreateTexture("DDGIIrradiance",
        { W, H, 1, 1, EPixelFormat::R16G16B16A16_SFLOAT,
          ETextureUsageFlags::Storage | ETextureUsageFlags::Sampled });

    if (!GDynamicRHI || !RayTracePSO || !UpdateIrradiancePSO || !UpdateVisibilityPSO || !EvaluatePSO)
    {
        return OutDDGI;
    }

    const uint32 Slot = static_cast<uint32>(FrameIndex % GMaxFramesInFlight);
    FrameSlot = Slot;
    FRHIBufferRef ActiveVolBuf = VolumeUniformBuffers[Slot];
    FRHIBufferRef ActiveLightBuf = PointLightBuffers[Slot];

    // Pack capped dynamic point light list for GPU-synchronized upload on RHIThread
    const uint32 LightCount = static_cast<uint32>(std::min<size_t>(Scene.PointLights.size(), MaxDDGIPointLights));
    TArray<FDDGIPointLightGPU> Packed(LightCount);
    for (uint32 i = 0; i < LightCount; ++i)
    {
        const auto& Src = Scene.PointLights[i];
        Packed[i].Position = { Src.Position.X, Src.Position.Y, Src.Position.Z };
        Packed[i].Radius = Src.Radius;
        Packed[i].Color = { Src.Color.X, Src.Color.Y, Src.Color.Z };
        Packed[i].Intensity = Src.Intensity;
    }

    // Fit DDGI volume tightly inside scene bounds (-3% inset) so outer probes
    // do not float outside or graze walls in enclosed rooms (e.g. Cornell Box).
    FVector BMin = SceneBounds.Min;
    FVector BMax = SceneBounds.Max;
    if ((BMax - BMin).SizeSquared() < 10.0f)
    {
        BMin = FVector(-1000.0f, -1000.0f, 0.0f);
        BMax = FVector(1000.0f, 1000.0f, 600.0f);
    }
    const FVector Extent = BMax - BMin;
    BMin = BMin + Extent * 0.03f;
    BMax = BMax - Extent * 0.03f;
    const FVector VolExtent = BMax - BMin;

    const uint32 PrevIdx = AtlasReadIdx;
    const uint32 CurrIdx = 1u - AtlasReadIdx;
    const bool bUsePrev = bHasPrevAtlas && (PrevIdx != CurrIdx) && bAtlasInitialized[PrevIdx];

    FRHIBufferRef ShadowDataBuf = (ShadowData && ShadowData->ShadowDataBuffer) ? ShadowData->ShadowDataBuffer : nullptr;

    const bool bUseRT = bHardwareRayQueryAvailable && GPUScene && GPUScene->HasAccelerationStructure();
    const bool bHasVox = GPUScene && GPUScene->HasVoxelGrid();

    FDDGIVolumeUniformGPU Vol{};
    Vol.VolumeMin = { BMin.X, BMin.Y, BMin.Z };
    Vol.VolumeMax = { BMax.X, BMax.Y, BMax.Z };
    Vol.ProbeSpacingX = std::max(10.0f, VolExtent.X / static_cast<float>(ProbeCountX - 1));
    Vol.ProbeSpacingY = std::max(10.0f, VolExtent.Y / static_cast<float>(ProbeCountY - 1));
    Vol.ProbeSpacingZ = std::max(10.0f, VolExtent.Z / static_cast<float>(ProbeCountZ - 1));
    const float MinSpacing = std::min({ Vol.ProbeSpacingX, Vol.ProbeSpacingY, Vol.ProbeSpacingZ });
    Vol.ProbeCountX = ProbeCountX;
    Vol.ProbeCountY = ProbeCountY;
    Vol.ProbeCountZ = ProbeCountZ;
    ComputeRandomBasis(FrameCounter, Vol.RandomBasis0, Vol.RandomBasis1, Vol.RandomBasis2);
    const float TargetHyst = std::clamp(Hysteresis, 0.0f, 0.99f);
    const float WarmupHyst = (FrameCounter > 0u)
        ? (static_cast<float>(FrameCounter) / static_cast<float>(FrameCounter + 1u))
        : 0.0f;
    Vol.Hysteresis = bUsePrev ? std::min(TargetHyst, WarmupHyst) : 0.0f;
    Vol.NormalBiasCm = std::min(std::max(1.0f, NormalBiasCm), MinSpacing * 0.35f);
    Vol.RaysPerProbe = RaysPerProbe;
    const FVector LDir = (-Scene.DirectionalLight.Direction).GetSafeNormal();
    Vol.DirLightDir = { LDir.X, LDir.Y, LDir.Z };
    Vol.DirLightIntensity = Scene.DirectionalLight.Intensity;
    Vol.DirLightColor = { Scene.DirectionalLight.Color.X, Scene.DirectionalLight.Color.Y, Scene.DirectionalLight.Color.Z };
    Vol.ShadowDataBufIdx = ShadowDataBuf ? ShadowDataBuf->GetBindlessIndex() : UINT32_MAX;
    Vol.PointLightBufIdx = ActiveLightBuf->GetBindlessIndex();
    Vol.PointLightCount = LightCount;
    Vol.FrameIndex = FrameCounter;
    Vol.bUseHardwareRayQuery = bUseRT ? 1u : 0u;
    Vol.InvViewProj.StoreFrom(View.InvViewProjMatrix);
    Vol.CameraPos = { View.CameraPosition.X, View.CameraPosition.Y, View.CameraPosition.Z };
    Vol.NearZ = View.NearZ;
    Vol.ViewportWidth = W;
    Vol.ViewportHeight = H;
    Vol.bHasPrevAtlas = bUsePrev ? 1u : 0u;
    Vol.GPUSceneInstanceBufIdx   = (GPUScene && GPUScene->InstanceBuffer) ? GPUScene->InstanceBuffer->GetBindlessIndex() : UINT32_MAX;
    Vol.GPUSceneVertexBufIdx     = (GPUScene && GPUScene->VertexPoolBuffer) ? GPUScene->VertexPoolBuffer->GetBindlessIndex() : UINT32_MAX;
    Vol.GPUSceneRTIndexBufIdx    = (GPUScene && GPUScene->RTIndexBuffer) ? GPUScene->RTIndexBuffer->GetBindlessIndex() : UINT32_MAX;
    Vol.GPUSceneRTTriMatBufIdx   = (GPUScene && GPUScene->RTTriangleMaterialBuffer) ? GPUScene->RTTriangleMaterialBuffer->GetBindlessIndex() : UINT32_MAX;
    Vol.GPUSceneMaterialBufIdx   = (GPUScene && GPUScene->MaterialBuffer) ? GPUScene->MaterialBuffer->GetBindlessIndex() : UINT32_MAX;
    Vol.GPUSceneRTInstInfoBufIdx = (GPUScene && GPUScene->RTInstanceInfoBuffer) ? GPUScene->RTInstanceInfoBuffer->GetBindlessIndex() : UINT32_MAX;
    Vol.VoxelGridBufIdx          = (bHasVox && GPUScene->VoxelGridBuffer) ? GPUScene->VoxelGridBuffer->GetBindlessIndex() : UINT32_MAX;
    Vol.LinearRepeatSamplerIdx   = LinearRepeatSampler ? LinearRepeatSampler->GetBindlessIndex() : LinearClampSampler->GetBindlessIndex();
    Vol.VoxelGridDimX            = FGPUScene::VoxelGridDimX;
    Vol.VoxelGridDimY            = FGPUScene::VoxelGridDimY;
    Vol.VoxelGridDimZ            = FGPUScene::VoxelGridDimZ;
    Vol.bHasVoxelGrid            = bHasVox ? 1u : 0u;
    Vol.MaxBounces               = std::clamp(MaxBounces, 1u, 8u);
    Vol.TLASSlot                 = GPUScene ? GPUScene->GetActiveTLASSlot() : 0u;
    {
        FRHIBufferRef SkinRTBuf = GPUScene ? GPUScene->GetActiveSkinnedRTBuffer() : nullptr;
        Vol.SkinnedRTInstBufIdx  = (SkinRTBuf && GPUScene->GetActiveSkinnedRTCount() > 0u) ? SkinRTBuf->GetBindlessIndex() : UINT32_MAX;
        Vol.SkinnedRTInstCount   = GPUScene ? GPUScene->GetActiveSkinnedRTCount() : 0u;
    }
    Vol.EmissiveTriBufIdx        = (GPUScene && GPUScene->HasEmissiveTriangles()) ? GPUScene->EmissiveTriangleBuffer->GetBindlessIndex() : UINT32_MAX;
    Vol.EmissiveTriCount         = (GPUScene && GPUScene->HasEmissiveTriangles()) ? GPUScene->GetEmissiveTriangleCount() : 0u;
    Vol.EmissiveTriLookupBufIdx  = (GPUScene && GPUScene->HasEmissiveTriangles() && GPUScene->RTTriangleEmissiveIndexBuffer) ? GPUScene->RTTriangleEmissiveIndexBuffer->GetBindlessIndex() : UINT32_MAX;
    Vol.RTPad0                   = 0u;
    Vol.RTPad1                   = 0u;

    FRDGTextureHandle CurrIrrH = Builder.RegisterExternalTexture(
        "DDGI_IrrAtlas_Curr", IrradianceAtlas[CurrIdx], bAtlasInitialized[CurrIdx] ? ERHIAccess::SRVCompute : ERHIAccess::Unknown);
    FRDGTextureHandle CurrVisH = Builder.RegisterExternalTexture(
        "DDGI_VisAtlas_Curr", VisibilityAtlas[CurrIdx], bAtlasInitialized[CurrIdx] ? ERHIAccess::SRVCompute : ERHIAccess::Unknown);
    Builder.QueueTextureExtraction(CurrIrrH, ERHIAccess::SRVCompute);
    Builder.QueueTextureExtraction(CurrVisH, ERHIAccess::SRVCompute);
    bAtlasInitialized[CurrIdx] = true;

    if (OutIrradianceAtlas)
    {
        *OutIrradianceAtlas = CurrIrrH;
    }

    FRDGTextureHandle PrevIrrH;
    FRDGTextureHandle PrevVisH;
    if (bUsePrev)
    {
        PrevIrrH = Builder.RegisterExternalTexture("DDGI_IrrAtlas_Prev", IrradianceAtlas[PrevIdx], ERHIAccess::SRVCompute);
        PrevVisH = Builder.RegisterExternalTexture("DDGI_VisAtlas_Prev", VisibilityAtlas[PrevIdx], ERHIAccess::SRVCompute);
    }

    // Pass 1: Trace 64 Spherical Fibonacci rays per probe (low-freq Sky/AABB/CSM/PointLights + multi-bounce fallback)
    TArray<FRDGTextureUsage> TraceReads;
    if (ShadowData && ShadowData->ShadowAtlas.IsValid())
    {
        TraceReads.push_back({ ShadowData->ShadowAtlas, ERHIAccess::SRVCompute });
    }
    if (bUsePrev)
    {
        TraceReads.push_back({ PrevIrrH, ERHIAccess::SRVCompute });
        TraceReads.push_back({ PrevVisH, ERHIAccess::SRVCompute });
    }

    FRDGBufferHandle RayRadianceH = Builder.RegisterExternalBuffer(
        "DDGI_RayRadiance", RayRadianceBuffer, ERHIAccess::SRVCompute);
    Builder.QueueBufferExtraction(RayRadianceH, ERHIAccess::SRVCompute);

    Builder.AddPass("DDGI_RayTrace", TraceReads, {}, {},
        { { RayRadianceH, ERHIAccess::UAVCompute } },
        [this, ActiveVolBuf, Vol, ActiveLightBuf, Packed = std::move(Packed), PrevIrrH, PrevVisH, bUsePrev](FRDGPassExecuteContext& Ctx)
    {
        auto& Cmd = Ctx.RHICmdList;
        Cmd.UpdateBuffer(ActiveVolBuf, &Vol, sizeof(Vol));
        if (!Packed.empty())
        {
            Cmd.UpdateBuffer(ActiveLightBuf, Packed.data(), Packed.size() * sizeof(FDDGIPointLightGPU));
        }
        Cmd.SetComputePipeline(RayTracePSO);
        FDDGIRayTracePC PC{};
        PC.VolumeBufIdx      = ActiveVolBuf->GetBindlessIndex();
        PC.RayRadianceBufIdx = RayRadianceBuffer->GetBindlessIndex();
        PC.PrevIrrAtlasIdx   = bUsePrev ? Ctx.GetTexture(PrevIrrH)->GetBindlessIndex() : IrradianceAtlas[0]->GetBindlessIndex();
        PC.PrevVisAtlasIdx   = bUsePrev ? Ctx.GetTexture(PrevVisH)->GetBindlessIndex() : VisibilityAtlas[0]->GetBindlessIndex();
        PC.LinearSamplerIdx  = LinearClampSampler->GetBindlessIndex();
        Cmd.SetPushConstants(&PC, sizeof(PC));
        Cmd.Dispatch(TotalProbes, 1u, 1u);
    }, /*bNeverCull=*/true);

    // Pass 2: Update Octahedral Irradiance Atlas (8x8 + 1px border)
    TArray<FRDGTextureUsage> IrrReads;
    if (bUsePrev) IrrReads.push_back({ PrevIrrH, ERHIAccess::SRVCompute });
    Builder.AddPass("DDGI_UpdateIrradiance", IrrReads, { { CurrIrrH, ERHIAccess::UAVCompute } },
        { { RayRadianceH, ERHIAccess::SRVCompute } }, {},
        [this, ActiveVolBuf, PrevIrrH, CurrIrrH, bUsePrev](FRDGPassExecuteContext& Ctx)
    {
        auto& Cmd = Ctx.RHICmdList;
        Cmd.SetComputePipeline(UpdateIrradiancePSO);
        FDDGIUpdatePC PC{};
        PC.VolumeBufIdx      = ActiveVolBuf->GetBindlessIndex();
        PC.RayRadianceBufIdx = RayRadianceBuffer->GetBindlessIndex();
        PC.PrevAtlasIdx      = bUsePrev ? Ctx.GetTexture(PrevIrrH)->GetBindlessIndex() : Ctx.GetTexture(CurrIrrH)->GetBindlessIndex();
        PC.OutAtlasUavIdx    = Ctx.GetTexture(CurrIrrH)->GetBindlessUAVIndex();
        PC.LinearSamplerIdx  = LinearClampSampler->GetBindlessIndex();
        Cmd.SetPushConstants(&PC, sizeof(PC));
        Cmd.Dispatch(TotalProbes, 1u, 1u);
    });

    // Pass 3: Update Chebyshev Visibility Atlas (16x16 + 1px border)
    TArray<FRDGTextureUsage> VisReads;
    if (bUsePrev) VisReads.push_back({ PrevVisH, ERHIAccess::SRVCompute });
    Builder.AddPass("DDGI_UpdateVisibility", VisReads, { { CurrVisH, ERHIAccess::UAVCompute } },
        { { RayRadianceH, ERHIAccess::SRVCompute } }, {},
        [this, ActiveVolBuf, PrevVisH, CurrVisH, bUsePrev](FRDGPassExecuteContext& Ctx)
    {
        auto& Cmd = Ctx.RHICmdList;
        Cmd.SetComputePipeline(UpdateVisibilityPSO);
        FDDGIUpdatePC PC{};
        PC.VolumeBufIdx      = ActiveVolBuf->GetBindlessIndex();
        PC.RayRadianceBufIdx = RayRadianceBuffer->GetBindlessIndex();
        PC.PrevAtlasIdx      = bUsePrev ? Ctx.GetTexture(PrevVisH)->GetBindlessIndex() : Ctx.GetTexture(CurrVisH)->GetBindlessIndex();
        PC.OutAtlasUavIdx    = Ctx.GetTexture(CurrVisH)->GetBindlessUAVIndex();
        PC.LinearSamplerIdx  = LinearClampSampler->GetBindlessIndex();
        Cmd.SetPushConstants(&PC, sizeof(PC));
        Cmd.Dispatch(TotalProbes, 1u, 1u);
    });

    // Pass 4: Trilinear 8-probe gather with Chebyshev variance visibility test
    Builder.AddPass("DDGI_Evaluate",
        { { CurrIrrH, ERHIAccess::SRVCompute }, { CurrVisH, ERHIAccess::SRVCompute },
          { GBuffer.GBufferB, ERHIAccess::SRVCompute }, { GBuffer.SceneDepth, ERHIAccess::SRVCompute } },
        { { OutDDGI, ERHIAccess::UAVCompute } },
        [this, ActiveVolBuf, CurrIrrH, CurrVisH, GBuffer, OutDDGI, W, H](FRDGPassExecuteContext& Ctx)
    {
        auto& Cmd = Ctx.RHICmdList;
        Cmd.SetComputePipeline(EvaluatePSO);
        FDDGIEvaluatePC PC{};
        PC.VolumeBufIdx      = ActiveVolBuf->GetBindlessIndex();
        PC.IrrAtlasIdx       = Ctx.GetTexture(CurrIrrH)->GetBindlessIndex();
        PC.VisAtlasIdx       = Ctx.GetTexture(CurrVisH)->GetBindlessIndex();
        PC.GBufferBIdx       = Ctx.GetTexture(GBuffer.GBufferB)->GetBindlessIndex();
        PC.DepthIdx          = Ctx.GetTexture(GBuffer.SceneDepth)->GetBindlessIndex();
        PC.LinearSamplerIdx  = LinearClampSampler->GetBindlessIndex();
        PC.NearestSamplerIdx = NearestClampSampler->GetBindlessIndex();
        PC.OutIrrUavIdx      = Ctx.GetTexture(OutDDGI)->GetBindlessUAVIndex();
        Cmd.SetPushConstants(&PC, sizeof(PC));
        Cmd.Dispatch((W + 7u) / 8u, (H + 7u) / 8u, 1u);
    });

    AtlasReadIdx = CurrIdx;
    bHasPrevAtlas = true;
    ++FrameCounter;
    return OutDDGI;
}
