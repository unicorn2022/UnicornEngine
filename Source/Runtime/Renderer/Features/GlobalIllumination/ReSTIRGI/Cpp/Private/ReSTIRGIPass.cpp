#include "UE59ExtendedGpuTypes.h"
#include "ReSTIRGIPass.h"
#include "DynamicRHI.h"
#include "ShaderCompiler.h"
#include "SharedGpuTypes.h"

namespace
{
    constexpr uint32 GReservoirStrideBytes = sizeof(FReSTIRGIHotReservoirGPU);
    static_assert(GReservoirStrideBytes == 32u, "Native ReSTIR GI reservoir stride must be 32 bytes");

    struct FReSTIRInitialPC
    {
        uint32 ViewBufIdx;
        uint32 DepthIdx;
        uint32 HiZIdx;
        uint32 GBufferBIdx;
        uint32 PrevColorIdx;
        uint32 LinearSamplerIdx;
        uint32 NearestSamplerIdx;
        uint32 OutReservoirBufIdx;
        uint32 OutDepthNormUavIdx;
        uint32 SHARCUniformBufIdx;
        uint32 SHARCTableBufIdx;
        uint32 PrevMomentsIdx;
        uint32 PrevResBufIdx;
        uint32 PrevDNIdx;
        uint32 MotionVecIdx;
        uint32 bEnableVarianceVRS;
        uint32 OutRawSHARCResBufIdx;
        uint32 Pad0;
        uint32 Pad1;
        uint32 Pad2;
    };
    static_assert(sizeof(FReSTIRInitialPC) == 80, "FReSTIRInitialPC must be 80 bytes");

    struct FReSTIRTemporalPC
    {
        uint32 ViewBufIdx;
        uint32 CurrResBufIdx;
        uint32 PrevResBufIdx;
        uint32 MotionVecIdx;
        uint32 CurrDNIdx;
        uint32 PrevDNIdx;
        uint32 NearestSamplerIdx;
        uint32 OutResBufIdx;
        uint32 bHasHistory;
        uint32 DepthIdx;
        uint32 PrevCamBufIdx;
        uint32 SHARCUniformBufIdx;
        uint32 SHARCTableBufIdx;
        uint32 Pad0;
        uint32 Pad1;
        uint32 Pad2;
    };
    static_assert(sizeof(FReSTIRTemporalPC) == 64, "FReSTIRTemporalPC must be 64 bytes");

    struct FReSTIRSpatialPC
    {
        uint32 ViewBufIdx;
        uint32 SrcResBufIdx;
        uint32 DstResBufIdx;
        uint32 CurrDNIdx;
        uint32 DepthIdx;
        uint32 NearestSamplerIdx;
        uint32 SearchRadiusPx;
        uint32 PassSeed;
        uint32 HiZIdx;
        uint32 bHasHiZ;
    };

    struct FReSTIRResolvePC
    {
        uint32 ViewBufIdx;
        uint32 ResBufIdx;
        uint32 CurrDNIdx;
        uint32 OutIrrUavIdx;
    };

    struct FReSTIRUpsamplePC
    {
        uint32 ViewBufIdx;
        uint32 TraceIrrIdx;
        uint32 CurrDNIdx;
        uint32 FullDepthIdx;
        uint32 FullGBufferBIdx;
        uint32 OutFullIrrUavIdx;
        uint32 Pad0;
        uint32 Pad1;
    };
}

FReSTIRGIPass::FReSTIRGIPass()
{
    Desc.TypeName = "ReSTIRGIPass";
    Desc.StageId = "GlobalIllumination";
    Desc.DisplayName = LOCTEXT("Pass_ReSTIRGI", "全局光照: ReSTIR GI (时空重采样)");
    Desc.Category = LOCTEXT("Cat_GI", "全局光照");
    Desc.BriefDescription = LOCTEXT("Pass_ReSTIRGI_Brief",
        "自适应 1/2~1/4 边长屏幕空间时空蓄水池重要性重采样全局光照（1-SPP 初始 RIS + 时域复用 + 对称 Pairwise MIS 空间复用 + 联合双边上采样），在 2K/4K 与复杂自发光场景下兼顾性能与低方差。");
    Desc.Inputs = {
        { "SceneDepth",        LOCTEXT("Pin_Depth", "场景深度 (D32F)"),         LOCTEXT("Pin_Depth_D", "反向 Z 深度"), EPassPinDirection::Input, EPassResourceKind::Texture2D, EPixelFormat::D32_SFLOAT },
        { "HiZPyramid",        LOCTEXT("Pin_HiZ", "Hi-Z 深度金字塔"),           LOCTEXT("Pin_HiZ_D", "可选粗粒度遮挡加速"), EPassPinDirection::Input, EPassResourceKind::Texture2D, EPixelFormat::R32_SFLOAT, 0.5f },
        { "GBuffer_NormalRoughness", LOCTEXT("Pin_GBuffer_NormalRoughness", "法线/粗糙度/清漆 (NormalRoughness)"), LOCTEXT("Pin_GBB_D", "八面体法线与粗糙度"), EPassPinDirection::Input, EPassResourceKind::Texture2D, EPixelFormat::R16G16B16A16_UNORM },
        { "MotionVector",      LOCTEXT("Pin_MV", "运动向量"),                   LOCTEXT("Pin_MV_D", "屏幕空间速度场"), EPassPinDirection::Input, EPassResourceKind::Texture2D, EPixelFormat::R16G16_SFLOAT },
        { "PrevSceneColorHDR", LOCTEXT("Pin_PrevHDR", "上帧光照颜色"),          LOCTEXT("Pin_PrevHDR_D", "用于多弹射能量反馈"), EPassPinDirection::Input, EPassResourceKind::Texture2D, EPixelFormat::R16G16B16A16_SFLOAT }
    };
    Desc.Outputs = {
        { "ReSTIRGIIrradiance", LOCTEXT("Pin_ReSTIRGI", "ReSTIR GI 间接辐照度"), LOCTEXT("Pin_ReSTIRGI_D", "RGB=间接辐照度, A=置信度"), EPassPinDirection::Output, EPassResourceKind::Texture2D, EPixelFormat::R16G16B16A16_SFLOAT, 0.5f }
    };
    Desc.PrivateResources = {
        { "ReservoirHistory[2]",   LOCTEXT("Res_ReSTIR_Res", "乒乓32B热压缩蓄水池"), EPassResourceKind::Buffer, "追踪分辨率 32B/px ×2 (省50%带宽)", 0, 8 * 1024 * 1024, true },
        { "DepthNormalHistory[2]", LOCTEXT("Res_ReSTIR_DN",  "乒乓历史深度法线"), EPassResourceKind::Texture2D, "追踪分辨率 RGBA32F ×2", 0, 16 * 1024 * 1024, true }
    };
}

uint32 FReSTIRGIPass::ResolveTraceDivisor(uint32 FullW, bool bFullResolution) const
{
    switch (ResolutionMode)
    {
    case EReSTIRGIResMode::Full:    return 1u;
    case EReSTIRGIResMode::Half:    return 2u;
    case EReSTIRGIResMode::Third:   return 3u;
    case EReSTIRGIResMode::Quarter: return 4u;
    case EReSTIRGIResMode::Auto:
    default:
        if (bFullResolution)
        {
            return (FullW >= 2500u) ? 2u : 1u;
        }
        return (FullW > 2880u) ? 4u : ((FullW > 1920u) ? 3u : 2u);
    }
}

FPassMemoryFootprint FReSTIRGIPass::GetMemoryFootprint(const FIntPoint& ViewportSize) const
{
    const uint32 Div = ResolveTraceDivisor(static_cast<uint32>(std::max(1, ViewportSize.X)), false);
    const uint64 HalfW = static_cast<uint64>(std::max(1u, static_cast<uint32>(std::max(1, ViewportSize.X)) / Div));
    const uint64 HalfH = static_cast<uint64>(std::max(1u, static_cast<uint32>(std::max(1, ViewportSize.Y)) / Div));
    const uint64 HalfPixels = HalfW * HalfH;
    FPassMemoryFootprint FP;
    FP.CpuPersistentBytes = 0;
    // 4 x 64B reservoirs (Init/Temp/History[2]) + DepthNormalHistory[2] (RGBA32F)
    FP.GpuPersistentBytes = HalfPixels * (GReservoirStrideBytes * 4ull + 16ull * 2ull)
                          + GMaxFramesInFlight * sizeof(FReSTIRViewUniformGPU);
    FP.GpuTransientEstBytes = HalfPixels * 8ull;
    return FP;
}

bool FReSTIRGIPass::Initialize(FDynamicRHI& RHI)
{
    bHardwareRayQueryAvailable = RHI.GetCapabilities().bRayQuery;
    UNICORN_LOG(LogRDG, Display, "ReSTIR GI 路径初始化: %s",
        bHardwareRayQueryAvailable ? "VK_KHR_ray_query 硬件光追" : "SS-ReSTIR (屏幕空间回退)");

    if (!bHardwareRayQueryAvailable)
    {
        Desc.DisplayName = LOCTEXT("Pass_SSReSTIRGI", "全局光照: SS-ReSTIR GI (屏幕空间回退)");
    }

    LinearClampSampler  = RHI.CreateSampler({ ESamplerFilter::Linear,  ESamplerAddressMode::ClampToEdge, 1.0f });
    LinearRepeatSampler = RHI.CreateSampler({ ESamplerFilter::Linear,  ESamplerAddressMode::Repeat,      4.0f });
    NearestClampSampler = RHI.CreateSampler({ ESamplerFilter::Nearest, ESamplerAddressMode::ClampToEdge, 1.0f });

    auto& SCM = FShaderCompilerManager::Get();
    auto LoadCS = [&](const char* Path, const char* Entry, const char* DebugName, const FShaderPermutationKey* PermKey = nullptr) -> FRHIComputePipelineStateRef
    {
        FShaderCompileRequest Req{ Path, Entry, EShaderFrequency::Compute };
        if (bHardwareRayQueryAvailable && PermKey)
        {
            Req.Defines.push_back({ "UNICORN_ENABLE_RAY_QUERY", "1" });
        }
        auto Out = PermKey ? SCM.CompilePermutation(Req, *PermKey) : SCM.CompileShader(Req);
        if (!Out.bSuccess) return nullptr;
        auto Shader = RHI.CreateShader(EShaderFrequency::Compute, Out.SpirvBytes, Entry, DebugName);
        if (!Shader) return nullptr;
        return RHI.CreateComputePipelineState(Shader, DebugName);
    };

    FShaderPermutationKey RTKey;
    RTKey.SetBool("USE_RAY_QUERY", bHardwareRayQueryAvailable);

    InitialPSO  = LoadCS("/Features/GlobalIllumination/ReSTIRGI/ReSTIRGIInitial.usf",  "MainCS",    "ReSTIRGI_InitialPSO", &RTKey);
    TemporalPSO = LoadCS("/Features/GlobalIllumination/ReSTIRGI/ReSTIRGITemporal.usf", "MainCS",    "ReSTIRGI_TemporalPSO", &RTKey);
    SpatialPSO  = LoadCS("/Features/GlobalIllumination/ReSTIRGI/ReSTIRGISpatial.usf",  "MainCS",    "ReSTIRGI_SpatialPSO", &RTKey);
    ResolvePSO       = LoadCS("/Features/GlobalIllumination/ReSTIRGI/ReSTIRGIDenoise.usf",  "ResolveCS", "ReSTIRGI_ResolvePSO");
    UpsamplePSO      = LoadCS("/Features/GlobalIllumination/ReSTIRGI/ReSTIRGIBilateralUpsample.usf", "UpsampleCS", "ReSTIRGI_BilateralUpsamplePSO");
    SHARCAgeEvictPSO = LoadCS("/Features/GlobalIllumination/ReSTIRGI/WorldRadianceHashGrid.usf", "SHARCAgeAndEvictCS",      "ReSTIRGI_SHARCAgePSO");
    SHARCInjectPSO   = LoadCS("/Features/GlobalIllumination/ReSTIRGI/WorldRadianceHashGrid.usf", "SHARCInjectReservoirsCS", "ReSTIRGI_SHARCInjectPSO");
    SHARCResolvePSO  = LoadCS("/Features/GlobalIllumination/ReSTIRGI/WorldRadianceHashGrid.usf", "SHARCResolveAccumCS",     "ReSTIRGI_SHARCResolvePSO");
    {
        constexpr uint32 kSHARCCapacity = 65536u;
        TArray<FSHARCCellGPU> ZeroCells(kSHARCCapacity, FSHARCCellGPU{});
        SHARCTableBuffer = RHI.CreateBuffer(
            { kSHARCCapacity * sizeof(FSHARCCellGPU), sizeof(FSHARCCellGPU),
              EBufferUsageFlags::StorageBuffer | EBufferUsageFlags::TransferDst,
              "ReSTIRGI_SHARC_3CascadeHashGrid" },
            ZeroCells.data());
        TArray<FSHARCAccumCellGPU> ZeroAccum(kSHARCCapacity, FSHARCAccumCellGPU{});
        SHARCAccumBuffer = RHI.CreateBuffer(
            { kSHARCCapacity * sizeof(FSHARCAccumCellGPU), sizeof(FSHARCAccumCellGPU),
              EBufferUsageFlags::StorageBuffer | EBufferUsageFlags::TransferDst,
              "ReSTIRGI_SHARC_FixedPointAccum" },
            ZeroAccum.data());
        TArray<FSHARCSH1PayloadGPU> ZeroSH1(kSHARCCapacity, FSHARCSH1PayloadGPU{});
        SHARCSH1PayloadBuffer = RHI.CreateBuffer(
            { kSHARCCapacity * sizeof(FSHARCSH1PayloadGPU), sizeof(FSHARCSH1PayloadGPU),
              EBufferUsageFlags::StorageBuffer | EBufferUsageFlags::TransferDst,
              "ReSTIRGI_SHARC_SH1Payload16B" },
            ZeroSH1.data());
        TArray<FSHARCSH1AccumCellGPU> ZeroSH1Acc(kSHARCCapacity, FSHARCSH1AccumCellGPU{});
        SHARCSH1AccumBuffer = RHI.CreateBuffer(
            { kSHARCCapacity * sizeof(FSHARCSH1AccumCellGPU), sizeof(FSHARCSH1AccumCellGPU),
              EBufferUsageFlags::StorageBuffer | EBufferUsageFlags::TransferDst,
              "ReSTIRGI_SHARC_SH1FixedAccum" },
            ZeroSH1Acc.data());
        for (uint32 s = 0; s < GMaxFramesInFlight; ++s)
        {
            PrevCameraBuffers[s] = RHI.CreateBuffer({
                sizeof(FReSTIRPrevCameraGPU), 16, EBufferUsageFlags::StorageBuffer | EBufferUsageFlags::CpuVisible,
                FString("ReSTIRGI_PrevCamera_") + std::to_string(s)
            });
            SHARCUniformBuffers[s] = RHI.CreateBuffer({
                sizeof(FSHARCUniformGPU), 16, EBufferUsageFlags::StorageBuffer | EBufferUsageFlags::CpuVisible,
                FString("ReSTIRGI_SHARCUniform_") + std::to_string(s)
            });
        }
    }

    for (uint32 i = 0; i < GMaxFramesInFlight; ++i)
    {
        FRHIBufferDesc UDesc;
        UDesc.SizeBytes = sizeof(FReSTIRViewUniformGPU);
        UDesc.Stride = 16;
        UDesc.Usage = EBufferUsageFlags::StorageBuffer | EBufferUsageFlags::CpuVisible;
        UDesc.DebugName = "ReSTIRGI_ViewUniform_" + std::to_string(i);
        ViewBuffers[i] = RHI.CreateBuffer(UDesc, nullptr);

        FRHIBufferDesc LDesc;
        LDesc.SizeBytes = MaxReSTIRPointLights * sizeof(FDDGIPointLightGPU);
        LDesc.Stride = sizeof(FDDGIPointLightGPU);
        LDesc.Usage = EBufferUsageFlags::StorageBuffer | EBufferUsageFlags::CpuVisible;
        LDesc.DebugName = "ReSTIRGI_PointLights_" + std::to_string(i);
        PointLightBuffers[i] = RHI.CreateBuffer(LDesc, nullptr);
    }

    return LinearClampSampler && LinearRepeatSampler && NearestClampSampler &&
           InitialPSO && TemporalPSO && SpatialPSO && ResolvePSO &&
           ViewBuffers[0] && PointLightBuffers[0];
}

void FReSTIRGIPass::ResetHistoryResources()
{
    for (uint32 i = 0; i < 2; ++i)
    {
        ReservoirHistory[i].reset();
        DepthNormalHistory[i].reset();
        bHistoryInitialized[i] = false;
    }
    InitReservoirBuf.reset();
    TempReservoirBuf.reset();
    RawSHARCReservoirBuf.reset();
    CachedHalfSize = { 0, 0 };
    HistoryReadIdx = 0;
    bHasHistory = false;
    bPendingSHARCClear = true;
    PrevFrameInvViewProj = FMatrix::Identity();
    PrevFrameCounter = 0u;
}

void FReSTIRGIPass::Shutdown()
{
    SHARCAgeEvictPSO.reset();
    SHARCResolvePSO.reset();
    SHARCInjectPSO.reset();
    SHARCSH1AccumBuffer.reset();
    SHARCSH1PayloadBuffer.reset();
    SHARCAccumBuffer.reset();
    SHARCTableBuffer.reset();
    for (auto& B : PrevCameraBuffers) B.reset();
    for (auto& B : SHARCUniformBuffers) B.reset();
    ResetHistoryResources();
    for (uint32 i = 0; i < GMaxFramesInFlight; ++i)
    {
        PointLightBuffers[i].reset();
        ViewBuffers[i].reset();
    }
    InitialPSO.reset();
    TemporalPSO.reset();
    SpatialPSO.reset();
    UpsamplePSO.reset();
    ResolvePSO.reset();
    LinearRepeatSampler.reset();
    LinearClampSampler.reset();
    NearestClampSampler.reset();
}

bool FReSTIRGIPass::EnsureHistoryResources(FDynamicRHI& RHI, uint32 HalfW, uint32 HalfH)
{
    if (CachedHalfSize.X == static_cast<int32>(HalfW) &&
        CachedHalfSize.Y == static_cast<int32>(HalfH) &&
        ReservoirHistory[0] && InitReservoirBuf && TempReservoirBuf && RawSHARCReservoirBuf && DepthNormalHistory[0])
    {
        return true;
    }

    ResetHistoryResources();
    const uint64 ResBytes = static_cast<uint64>(HalfW) * static_cast<uint64>(HalfH) * GReservoirStrideBytes;
    const ETextureUsageFlags HistTexFlags = ETextureUsageFlags::Sampled | ETextureUsageFlags::Storage;

    FRHIBufferDesc ScratchDesc;
    ScratchDesc.SizeBytes = ResBytes;
    ScratchDesc.Stride = GReservoirStrideBytes;
    ScratchDesc.Usage = EBufferUsageFlags::StorageBuffer;
    ScratchDesc.DebugName = "ReSTIRGI_InitReservoir";
    InitReservoirBuf = RHI.CreateBuffer(ScratchDesc, nullptr);
    ScratchDesc.DebugName = "ReSTIRGI_TempReservoir";
    TempReservoirBuf = RHI.CreateBuffer(ScratchDesc, nullptr);
    ScratchDesc.DebugName = "ReSTIRGI_RawSHARCReservoir";
    RawSHARCReservoirBuf = RHI.CreateBuffer(ScratchDesc, nullptr);

    for (uint32 i = 0; i < 2; ++i)
    {
        FRHIBufferDesc ResDesc;
        ResDesc.SizeBytes = ResBytes;
        ResDesc.Stride = GReservoirStrideBytes;
        ResDesc.Usage = EBufferUsageFlags::StorageBuffer;
        ResDesc.DebugName = "ReSTIRGI_ReservoirHist_" + std::to_string(i);
        ReservoirHistory[i] = RHI.CreateBuffer(ResDesc, nullptr);

        FRHITextureDesc TexDesc;
        TexDesc.Width = HalfW;
        TexDesc.Height = HalfH;
        TexDesc.Depth = 1;
        TexDesc.MipLevels = 1;
        TexDesc.Usage = HistTexFlags;

        TexDesc.Format = EPixelFormat::R32G32B32A32_SFLOAT;
        TexDesc.DebugName = "ReSTIRGI_DepthNormHist_" + std::to_string(i);
        DepthNormalHistory[i] = RHI.CreateTexture2D(TexDesc, nullptr, 0);

        bHistoryInitialized[i] = false;
    }

    // Native 32B FReSTIRGIHotReservoirGPU used directly for Init/Temp/ReservoirHistory[2] (0 redundant ColdSampleBuffer)
    CachedHalfSize = { static_cast<int32>(HalfW), static_cast<int32>(HalfH) };
    HistoryReadIdx = 0;
    bHasHistory = false;
    return ReservoirHistory[0] && InitReservoirBuf && TempReservoirBuf && RawSHARCReservoirBuf && DepthNormalHistory[0];
}

FRDGTextureHandle FReSTIRGIPass::AddToRDG(
    FRDGBuilder& Builder,
    const FGBufferTargets& GBuffer,
    FRDGTextureHandle HiZHandle,
    FRDGTextureHandle PrevSceneColorHDR,
    const FSceneView& View,
    uint64 FrameIndex,
    const FScene* Scene,
    const FCascadedShadowData* ShadowData,
    const FGPUScene* GPUScene,
    bool bFullResolution,
    FRHITextureRef PrevSVGFMomentsTex,
    FRDGBufferHandle* OutSHARCTableHandle,
    FRDGBufferHandle* OutSHARCSH1Handle)
{
    const uint32 FullW = static_cast<uint32>(std::max(1, View.ViewportSize.X));
    const uint32 FullH = static_cast<uint32>(std::max(1, View.ViewportSize.Y));
    const uint32 Div = ResolveTraceDivisor(FullW, bFullResolution);
    LastTraceDivisor = Div;
    const uint32 HalfW = std::max(1u, FullW / Div);
    const uint32 HalfH = std::max(1u, FullH / Div);

    const ETextureUsageFlags UavFlags = ETextureUsageFlags::Storage | ETextureUsageFlags::Sampled;
    const bool bNeedUpsample = (Div > 1u) && (UpsamplePSO != nullptr);
    FRHITextureDesc TraceDesc{ HalfW, HalfH, 1, 1, EPixelFormat::R16G16B16A16_SFLOAT, UavFlags };
    FRHITextureDesc OutDesc{ bNeedUpsample ? FullW : HalfW, bNeedUpsample ? FullH : HalfH, 1, 1, EPixelFormat::R16G16B16A16_SFLOAT, UavFlags };
    FRDGTextureHandle OutputTex = Builder.CreateTexture("ReSTIRGIIrradiance", OutDesc);

    if (!GDynamicRHI || !InitialPSO || !EnsureHistoryResources(*GDynamicRHI, HalfW, HalfH))
    {
        return OutputTex;
    }

    const uint32 PrevIdx = HistoryReadIdx;
    const uint32 CurrIdx = 1u - HistoryReadIdx;
    const uint32 Slot = static_cast<uint32>(FrameIndex % GMaxFramesInFlight);
    FrameSlot = Slot;
    const uint32 CurrFrame = (FrameIndex > 0) ? static_cast<uint32>(FrameIndex) : FrameCounter++;

    FRHIBufferRef ActiveViewBuf  = ViewBuffers[Slot];
    FRHIBufferRef ActiveLightBuf = PointLightBuffers[Slot];
    FRHIBufferRef InitResBuf     = InitReservoirBuf;
    FRHIBufferRef TempResBuf     = TempReservoirBuf;
    FRHIBufferRef PrevResBuf     = ReservoirHistory[PrevIdx];
    FRHIBufferRef CurrResBuf     = ReservoirHistory[CurrIdx];

    const bool bCanUseHist   = bHasHistory && bHistoryInitialized[PrevIdx];
    const bool bHasHiZ       = HiZHandle.IsValid();
    const bool bHasPrevColor = PrevSceneColorHDR.IsValid();
    const bool bUseRT        = bHardwareRayQueryAvailable && Scene && GPUScene && GPUScene->HasAccelerationStructure();

    const uint32 LightCount = Scene ? static_cast<uint32>(std::min<size_t>(Scene->PointLights.size(), MaxReSTIRPointLights)) : 0u;
    TArray<FDDGIPointLightGPU> PackedLights(LightCount);
    if (Scene)
    {
        for (uint32 i = 0; i < LightCount; ++i)
        {
            const auto& Src = Scene->PointLights[i];
            PackedLights[i].Position  = { Src.Position.X, Src.Position.Y, Src.Position.Z };
            PackedLights[i].Radius    = Src.Radius;
            PackedLights[i].Color     = { Src.Color.X, Src.Color.Y, Src.Color.Z };
            PackedLights[i].Intensity = Src.Intensity;
        }
    }

    FRHIBufferRef ShadowDataBuf = (ShadowData && ShadowData->ShadowDataBuffer) ? ShadowData->ShadowDataBuffer : nullptr;

    FReSTIRViewUniformGPU ViewData{};
    ViewData.ViewProj.StoreFrom(View.ViewProjMatrix);
    ViewData.InvViewProj.StoreFrom(View.InvViewProjMatrix);
    ViewData.PrevViewProj.StoreFrom(View.PrevViewProjMatrix);
    ViewData.CameraPos     = { View.CameraPosition.X, View.CameraPosition.Y, View.CameraPosition.Z };
    ViewData.NearZ         = View.NearZ;
    ViewData.FarZ          = View.FarZ;
    ViewData.FullW         = FullW;
    ViewData.FullH         = FullH;
    ViewData.HalfW         = HalfW;
    ViewData.HalfH         = HalfH;
    ViewData.FrameIdx      = CurrFrame;
    ViewData.RaySteps      = std::clamp(RaySteps, 8u, 32u);
    ViewData.RayRadiusCm   = std::max(50.0f, RayRadiusCm);
    ViewData.ThicknessCm   = std::max(10.0f, ThicknessCm);
    ViewData.bHasHiZ       = bHasHiZ ? 1u : 0u;
    ViewData.bHasPrevColor = bHasPrevColor ? 1u : 0u;
    ViewData.bUseHardwareRayQuery = bUseRT ? 1u : 0u;
    if (Scene)
    {
        const FVector LDir = (-Scene->DirectionalLight.Direction).GetSafeNormal();
        ViewData.DirLightDir       = { LDir.X, LDir.Y, LDir.Z };
        ViewData.DirLightIntensity = Scene->DirectionalLight.Intensity;
        ViewData.DirLightColor     = { Scene->DirectionalLight.Color.X, Scene->DirectionalLight.Color.Y, Scene->DirectionalLight.Color.Z };
    }
    ViewData.ShadowDataBufIdx         = ShadowDataBuf ? ShadowDataBuf->GetBindlessIndex() : UINT32_MAX;
    ViewData.PointLightBufIdx         = ActiveLightBuf ? ActiveLightBuf->GetBindlessIndex() : UINT32_MAX;
    ViewData.PointLightCount          = LightCount;
    ViewData.LinearRepeatSamplerIdx   = LinearRepeatSampler ? LinearRepeatSampler->GetBindlessIndex() : LinearClampSampler->GetBindlessIndex();
    ViewData.GPUSceneInstanceBufIdx   = (GPUScene && GPUScene->InstanceBuffer) ? GPUScene->InstanceBuffer->GetBindlessIndex() : UINT32_MAX;
    ViewData.GPUSceneVertexBufIdx     = (GPUScene && GPUScene->VertexPoolBuffer) ? GPUScene->VertexPoolBuffer->GetBindlessIndex() : UINT32_MAX;
    ViewData.GPUSceneRTIndexBufIdx    = (GPUScene && GPUScene->RTIndexBuffer) ? GPUScene->RTIndexBuffer->GetBindlessIndex() : UINT32_MAX;
    ViewData.GPUSceneRTTriMatBufIdx   = (GPUScene && GPUScene->RTTriangleMaterialBuffer) ? GPUScene->RTTriangleMaterialBuffer->GetBindlessIndex() : UINT32_MAX;
    ViewData.GPUSceneMaterialBufIdx   = (GPUScene && GPUScene->MaterialBuffer) ? GPUScene->MaterialBuffer->GetBindlessIndex() : UINT32_MAX;
    ViewData.GPUSceneRTInstInfoBufIdx = (GPUScene && GPUScene->RTInstanceInfoBuffer) ? GPUScene->RTInstanceInfoBuffer->GetBindlessIndex() : UINT32_MAX;
    ViewData.EmissiveTriBufIdx        = (GPUScene && GPUScene->HasEmissiveTriangles()) ? GPUScene->EmissiveTriangleBuffer->GetBindlessIndex() : UINT32_MAX;
    ViewData.EmissiveTriCount         = (GPUScene && GPUScene->HasEmissiveTriangles()) ? GPUScene->GetEmissiveTriangleCount() : 0u;
    ViewData.MaxBounces               = std::clamp(MaxBounces, 1u, 8u);
    ViewData.TLASSlot                 = GPUScene ? GPUScene->GetActiveTLASSlot() : 0u;
    {
        FRHIBufferRef SkinRTBuf = GPUScene ? GPUScene->GetActiveSkinnedRTBuffer() : nullptr;
        ViewData.SkinnedRTInstBufIdx  = (SkinRTBuf && GPUScene->GetActiveSkinnedRTCount() > 0u) ? SkinRTBuf->GetBindlessIndex() : UINT32_MAX;
        ViewData.SkinnedRTInstCount   = GPUScene ? GPUScene->GetActiveSkinnedRTCount() : 0u;
    }
    ViewData.EmissiveTriLookupBufIdx  = (GPUScene && GPUScene->HasEmissiveTriangles() && GPUScene->RTTriangleEmissiveIndexBuffer) ? GPUScene->RTTriangleEmissiveIndexBuffer->GetBindlessIndex() : UINT32_MAX;

    FRDGTextureHandle CurrDNH = Builder.RegisterExternalTexture(
        "ReSTIRGI_CurrDN", DepthNormalHistory[CurrIdx], bHistoryInitialized[CurrIdx] ? ERHIAccess::SRVCompute : ERHIAccess::Unknown);
    Builder.QueueTextureExtraction(CurrDNH, ERHIAccess::SRVCompute);
    bHistoryInitialized[CurrIdx] = true;

    FRDGTextureHandle PrevDNH;
    if (bCanUseHist)
    {
        PrevDNH = Builder.RegisterExternalTexture("ReSTIRGI_PrevDN", DepthNormalHistory[PrevIdx], ERHIAccess::SRVCompute);
    }

    const uint32 GroupsX = (HalfW + 7u) / 8u;
    const uint32 GroupsY = (HalfH + 7u) / 8u;

    // Register ReSTIR reservoir buffers as first-class RDG resources for automatic RAW/WAW/WAR barriers
    FRDGBufferHandle InitResH = Builder.RegisterExternalBuffer("ReSTIRGI_InitRes", InitResBuf, ERHIAccess::UAVCompute);
    FRDGBufferHandle TempResH = Builder.RegisterExternalBuffer("ReSTIRGI_TempRes", TempResBuf, ERHIAccess::UAVCompute);
    FRDGBufferHandle RawSHARCH = Builder.RegisterExternalBuffer("ReSTIRGI_RawSHARC", RawSHARCReservoirBuf, ERHIAccess::UAVCompute);
    FRDGBufferHandle CurrResH = Builder.RegisterExternalBuffer("ReSTIRGI_CurrRes", CurrResBuf, ERHIAccess::UAVCompute);
    FRDGBufferHandle PrevResH = (PrevResBuf == CurrResBuf)
        ? CurrResH
        : Builder.RegisterExternalBuffer("ReSTIRGI_PrevRes", PrevResBuf, ERHIAccess::SRVCompute);

    const bool bSHARCReady = SHARCAgeEvictPSO && SHARCInjectPSO && SHARCResolvePSO && SHARCTableBuffer && SHARCAccumBuffer && SHARCUniformBuffers[Slot];
    const bool bSH1Active  = bSHARCReady && bEnableSHARCSH1Directional && SHARCSH1PayloadBuffer && SHARCSH1AccumBuffer;
    FRDGBufferHandle SHARCTableH;
    FRDGBufferHandle SHARCAccumH;
    FRDGBufferHandle SHARCSH1PayH;
    FRDGBufferHandle SHARCSH1AccH;
    FRHIBufferRef SHARCUBuf = bSHARCReady ? SHARCUniformBuffers[Slot] : nullptr;
    if (bSHARCReady)
    {
        SHARCTableH = Builder.RegisterExternalBuffer("ReSTIRGI_SHARCTable", SHARCTableBuffer, ERHIAccess::UAVCompute);
        SHARCAccumH = Builder.RegisterExternalBuffer("ReSTIRGI_SHARCAccum", SHARCAccumBuffer, ERHIAccess::UAVCompute);
        Builder.QueueBufferExtraction(SHARCTableH, ERHIAccess::SRVCompute);
        Builder.QueueBufferExtraction(SHARCAccumH, ERHIAccess::UAVCompute);
        if (OutSHARCTableHandle) *OutSHARCTableHandle = SHARCTableH;
        if (bSH1Active)
        {
            SHARCSH1PayH = Builder.RegisterExternalBuffer("ReSTIRGI_SHARCSH1Payload", SHARCSH1PayloadBuffer, ERHIAccess::UAVCompute);
            SHARCSH1AccH = Builder.RegisterExternalBuffer("ReSTIRGI_SHARCSH1Accum", SHARCSH1AccumBuffer, ERHIAccess::UAVCompute);
            Builder.QueueBufferExtraction(SHARCSH1PayH, ERHIAccess::SRVCompute);
            Builder.QueueBufferExtraction(SHARCSH1AccH, ERHIAccess::UAVCompute);
            if (OutSHARCSH1Handle) *OutSHARCSH1Handle = SHARCSH1PayH;
        }

        FSHARCUniformGPU SHARCU{};
        SHARCU.CameraCenter          = { View.CameraPosition.X, View.CameraPosition.Y, View.CameraPosition.Z };
        SHARCU.BaseVoxelSizeCm       = 20.0f;
        SHARCU.TableCapacity         = 65536u;
        SHARCU.FrameIndex            = CurrFrame;
        SHARCU.TemporalHysteresis    = 0.90f;
        SHARCU.MaxStaleFrames        = 90u;
        SHARCU.SkyFallbackRadiance   = { 0.08f, 0.11f, 0.16f, 1.0f };
        SHARCU.bEnableSH1Directional = bSH1Active ? 1u : 0u;
        SHARCU.SH1PayloadBufIdx      = bSH1Active ? SHARCSH1PayloadBuffer->GetBindlessIndex() : UINT32_MAX;

        TArray<FRDGBufferUsage> AgeWrites = { { SHARCTableH, ERHIAccess::UAVCompute } };
        if (bSH1Active) AgeWrites.push_back({ SHARCSH1PayH, ERHIAccess::UAVCompute });
        const bool bClearSHARC = bPendingSHARCClear;
        bPendingSHARCClear = false;
        if (bClearSHARC)
        {
            AgeWrites.push_back({ SHARCAccumH, ERHIAccess::UAVCompute });
            if (bSH1Active) AgeWrites.push_back({ SHARCSH1AccH, ERHIAccess::UAVCompute });
        }

        Builder.AddPass(
            "ReSTIRGI_SHARCAgeAndEvict",
            {}, {}, {},
            AgeWrites,
            [this, SHARCUBuf, SHARCU, bSH1Active, bClearSHARC](FRDGPassExecuteContext& Ctx)
            {
                auto& Cmd = Ctx.RHICmdList;
                if (bClearSHARC)
                {
                    Cmd.RHIMemoryBarrier(ERHIAccess::UAVCompute | ERHIAccess::SRVCompute | ERHIAccess::CopyDst, ERHIAccess::CopyDst);
                    Cmd.FillBuffer(SHARCTableBuffer, 0, SHARCTableBuffer->GetSize(), 0u);
                    Cmd.FillBuffer(SHARCAccumBuffer, 0, SHARCAccumBuffer->GetSize(), 0u);
                    if (bSH1Active)
                    {
                        Cmd.FillBuffer(SHARCSH1PayloadBuffer, 0, SHARCSH1PayloadBuffer->GetSize(), 0u);
                        Cmd.FillBuffer(SHARCSH1AccumBuffer, 0, SHARCSH1AccumBuffer->GetSize(), 0u);
                    }
                    Cmd.RHIMemoryBarrier(ERHIAccess::CopyDst, ERHIAccess::UAVCompute);
                    Cmd.UpdateBuffer(SHARCUBuf, &SHARCU, sizeof(SHARCU));
                    return;
                }
                Cmd.UpdateBuffer(SHARCUBuf, &SHARCU, sizeof(SHARCU));
                struct FSHARCAgePC
                {
                    uint32 SHARCUniformBufIdx;
                    uint32 SHARCTableUavBufIdx;
                    uint32 SrcReservoirBufIdx;
                    uint32 SHARCAccumUavBufIdx;
                    uint32 SHARCSH1PayloadUavIdx;
                    uint32 ReservoirCount;
                    uint32 SampleStride;
                    uint32 SHARCSH1AccumUavIdx;
                } SPC{};
                SPC.SHARCUniformBufIdx    = SHARCUBuf->GetBindlessIndex();
                SPC.SHARCTableUavBufIdx   = SHARCTableBuffer->GetBindlessIndex();
                SPC.SHARCSH1PayloadUavIdx = bSH1Active ? SHARCSH1PayloadBuffer->GetBindlessIndex() : UINT32_MAX;
                SPC.SHARCSH1AccumUavIdx   = bSH1Active ? SHARCSH1AccumBuffer->GetBindlessIndex()   : UINT32_MAX;
                Cmd.SetComputePipeline(SHARCAgeEvictPSO);
                Cmd.SetPushConstants(&SPC, sizeof(SPC));
                Cmd.Dispatch(65536u / 64u, 1u, 1u);
            });
    }

    // 1. Variance-Guided Variable-Rate Initial Candidate Sampling (RIS) + Closed-Loop 3-Cascade SHARC!
    const bool bUseVRS = bEnableVarianceGuidedVRS && bCanUseHist && GBuffer.MotionVector.IsValid();
    FRDGTextureHandle PrevSVGFMomH;
    if (bUseVRS && PrevSVGFMomentsTex)
    {
        PrevSVGFMomH = Builder.RegisterExternalTexture("SVGF_PrevMom_ForReSTIRVRS", PrevSVGFMomentsTex, ERHIAccess::SRVCompute);
    }

    TArray<FRDGTextureUsage> InitReads = {
        { GBuffer.SceneDepth, ERHIAccess::SRVCompute },
        { GBuffer.GBufferB,   ERHIAccess::SRVCompute }
    };
    if (bHasHiZ)       InitReads.push_back({ HiZHandle, ERHIAccess::SRVCompute });
    if (bHasPrevColor) InitReads.push_back({ PrevSceneColorHDR, ERHIAccess::SRVCompute });
    if (bUseVRS)
    {
        InitReads.push_back({ GBuffer.MotionVector, ERHIAccess::SRVCompute });
        InitReads.push_back({ PrevDNH, ERHIAccess::SRVCompute });
        if (PrevSVGFMomH.IsValid())
        {
            InitReads.push_back({ PrevSVGFMomH, ERHIAccess::SRVCompute });
        }
    }
    if (ShadowData && ShadowData->ShadowAtlas.IsValid())
    {
        InitReads.push_back({ ShadowData->ShadowAtlas, ERHIAccess::SRVCompute });
    }

    TArray<FRDGBufferUsage> InitBufReads;
    if (bSHARCReady) InitBufReads.push_back({ SHARCTableH, ERHIAccess::SRVCompute });
    if (bSH1Active)  InitBufReads.push_back({ SHARCSH1PayH, ERHIAccess::SRVCompute });
    if (bUseVRS)     InitBufReads.push_back({ PrevResH, ERHIAccess::SRVCompute });

    Builder.AddPass("ReSTIRGI_InitialSample", InitReads, { { CurrDNH, ERHIAccess::UAVCompute } },
        InitBufReads, { { InitResH, ERHIAccess::UAVCompute }, { RawSHARCH, ERHIAccess::UAVCompute } },
        [this, ActiveViewBuf, ViewData, ActiveLightBuf, PackedLights = std::move(PackedLights), GBuffer, HiZHandle, PrevSceneColorHDR, PrevDNH, PrevSVGFMomH, PrevResBuf, InitResBuf, CurrDNH, SHARCUBuf, bSHARCReady, bHasHiZ, bHasPrevColor, bUseVRS, GroupsX, GroupsY](FRDGPassExecuteContext& Ctx)
    {
        auto& Cmd = Ctx.RHICmdList;
        Cmd.UpdateBuffer(ActiveViewBuf, &ViewData, sizeof(ViewData));
        if (ActiveLightBuf && !PackedLights.empty())
        {
            Cmd.UpdateBuffer(ActiveLightBuf, PackedLights.data(), PackedLights.size() * sizeof(FDDGIPointLightGPU));
        }
        Cmd.SetComputePipeline(InitialPSO);

        FReSTIRInitialPC PC{};
        PC.ViewBufIdx         = ActiveViewBuf->GetBindlessIndex();
        PC.DepthIdx           = Ctx.GetTexture(GBuffer.SceneDepth)->GetBindlessIndex();
        PC.HiZIdx             = bHasHiZ ? Ctx.GetTexture(HiZHandle)->GetBindlessIndex() : PC.DepthIdx;
        PC.GBufferBIdx        = Ctx.GetTexture(GBuffer.GBufferB)->GetBindlessIndex();
        PC.PrevColorIdx       = bHasPrevColor ? Ctx.GetTexture(PrevSceneColorHDR)->GetBindlessIndex() : PC.GBufferBIdx;
        PC.LinearSamplerIdx   = LinearClampSampler->GetBindlessIndex();
        PC.NearestSamplerIdx  = NearestClampSampler->GetBindlessIndex();
        PC.OutReservoirBufIdx = InitResBuf->GetBindlessIndex();
        PC.OutDepthNormUavIdx = Ctx.GetTexture(CurrDNH)->GetBindlessUAVIndex();
        PC.SHARCUniformBufIdx = (bSHARCReady && SHARCUBuf) ? SHARCUBuf->GetBindlessIndex() : UINT32_MAX;
        PC.SHARCTableBufIdx   = (bSHARCReady && SHARCTableBuffer) ? SHARCTableBuffer->GetBindlessIndex() : UINT32_MAX;
        PC.PrevMomentsIdx     = (bUseVRS && PrevSVGFMomH.IsValid()) ? Ctx.GetTexture(PrevSVGFMomH)->GetBindlessIndex() : UINT32_MAX;
        PC.PrevResBufIdx      = (bUseVRS && PrevResBuf) ? PrevResBuf->GetBindlessIndex() : UINT32_MAX;
        PC.PrevDNIdx          = (bUseVRS && PrevDNH.IsValid()) ? Ctx.GetTexture(PrevDNH)->GetBindlessIndex() : UINT32_MAX;
        PC.MotionVecIdx         = bUseVRS ? Ctx.GetTexture(GBuffer.MotionVector)->GetBindlessIndex() : UINT32_MAX;
        PC.bEnableVarianceVRS   = bUseVRS ? 1u : 0u;
        PC.OutRawSHARCResBufIdx = RawSHARCReservoirBuf ? RawSHARCReservoirBuf->GetBindlessIndex() : UINT32_MAX;

        Cmd.SetPushConstants(&PC, sizeof(PC));
        Cmd.Dispatch(GroupsX, GroupsY, 1);
    });

    // 2. Temporal reuse + 1/4 Checkerboard Sparse Reactive Radiance Validation & Dynamic M-Clamp!
    TArray<FRDGTextureUsage> TempReads = {
        { GBuffer.MotionVector, ERHIAccess::SRVCompute },
        { CurrDNH,              ERHIAccess::SRVCompute },
        { GBuffer.SceneDepth,   ERHIAccess::SRVCompute }
    };
    if (bCanUseHist) TempReads.push_back({ PrevDNH, ERHIAccess::SRVCompute });
    if (ShadowData && ShadowData->ShadowAtlas.IsValid())
    {
        TempReads.push_back({ ShadowData->ShadowAtlas, ERHIAccess::SRVCompute });
    }
    TArray<FRDGBufferUsage> TempBufReads = {
        { InitResH, ERHIAccess::SRVCompute },
        { PrevResH, ERHIAccess::SRVCompute }
    };
    if (bSHARCReady) TempBufReads.push_back({ SHARCTableH, ERHIAccess::SRVCompute });
    if (bSH1Active)  TempBufReads.push_back({ SHARCSH1PayH, ERHIAccess::SRVCompute });

    FRHIBufferRef PrevCamBuf = PrevCameraBuffers[Slot];
    FReSTIRPrevCameraGPU PrevCamData{};
    PrevCamData.PrevInvViewProj.StoreFrom(bCanUseHist ? PrevFrameInvViewProj : View.InvViewProjMatrix);
    PrevCamData.PrevNearZ    = bCanUseHist ? PrevFrameNearZ   : View.NearZ;
    PrevCamData.PrevFullW    = bCanUseHist ? PrevFrameFullW   : ViewData.FullW;
    PrevCamData.PrevFullH    = bCanUseHist ? PrevFrameFullH   : ViewData.FullH;
    PrevCamData.PrevFrameIdx = bCanUseHist ? PrevFrameCounter : ViewData.FrameIdx;

    Builder.AddPass("ReSTIRGI_TemporalReuse", TempReads, {},
        TempBufReads,
        { { CurrResH, ERHIAccess::UAVCompute } },
        [this, ActiveViewBuf, GBuffer, PrevCamBuf, PrevCamData, InitResBuf, PrevResBuf, CurrResBuf, CurrDNH, PrevDNH, SHARCUBuf, bSHARCReady, bCanUseHist, GroupsX, GroupsY](FRDGPassExecuteContext& Ctx)
    {
        auto& Cmd = Ctx.RHICmdList;
        Cmd.SetComputePipeline(TemporalPSO);

        FReSTIRTemporalPC PC{};
        PC.ViewBufIdx        = ActiveViewBuf->GetBindlessIndex();
        PC.CurrResBufIdx     = InitResBuf->GetBindlessIndex();
        PC.PrevResBufIdx     = PrevResBuf->GetBindlessIndex();
        PC.MotionVecIdx      = Ctx.GetTexture(GBuffer.MotionVector)->GetBindlessIndex();
        PC.CurrDNIdx         = Ctx.GetTexture(CurrDNH)->GetBindlessIndex();
        PC.PrevDNIdx         = bCanUseHist ? Ctx.GetTexture(PrevDNH)->GetBindlessIndex() : PC.CurrDNIdx;
        PC.NearestSamplerIdx = NearestClampSampler->GetBindlessIndex();
        PC.OutResBufIdx      = CurrResBuf->GetBindlessIndex();
        PC.bHasHistory       = bCanUseHist ? 1u : 0u;
        PC.DepthIdx          = Ctx.GetTexture(GBuffer.SceneDepth)->GetBindlessIndex();
        if (PrevCamBuf)
        {
            Cmd.UpdateBuffer(PrevCamBuf, &PrevCamData, sizeof(PrevCamData));
            PC.PrevCamBufIdx = PrevCamBuf->GetBindlessIndex();
        }
        else
        {
            PC.PrevCamBufIdx = UINT32_MAX;
        }
        PC.SHARCUniformBufIdx = (bSHARCReady && SHARCUBuf) ? SHARCUBuf->GetBindlessIndex() : UINT32_MAX;
        PC.SHARCTableBufIdx   = (bSHARCReady && SHARCTableBuffer) ? SHARCTableBuffer->GetBindlessIndex() : UINT32_MAX;

        Cmd.SetPushConstants(&PC, sizeof(PC));
        Cmd.Dispatch(GroupsX, GroupsY, 1);
    }, /*bNeverCull=*/true);

    // 3. Spatial reuse (1 pass: ~20px full-res equivalent radius) reading pure temporal history without mutating CurrResBuf
    TArray<FRDGTextureUsage> SpatialReads = {
        { CurrDNH,            ERHIAccess::SRVCompute },
        { GBuffer.SceneDepth, ERHIAccess::SRVCompute }
    };
    if (bHasHiZ) SpatialReads.push_back({ HiZHandle, ERHIAccess::SRVCompute });
    const uint32 SpatialRadiusPx = std::clamp(20u / Div, 5u, 12u);
    Builder.AddPass("ReSTIRGI_SpatialReuse_0", SpatialReads, {},
        { { CurrResH, ERHIAccess::SRVCompute } },
        { { TempResH, ERHIAccess::UAVCompute } },
        [this, ActiveViewBuf, GBuffer, HiZHandle, bHasHiZ, CurrResBuf, TempResBuf, CurrDNH, SpatialRadiusPx, GroupsX, GroupsY](FRDGPassExecuteContext& Ctx)
    {
        auto& Cmd = Ctx.RHICmdList;
        Cmd.SetComputePipeline(SpatialPSO);
        FReSTIRSpatialPC PC{};
        PC.ViewBufIdx        = ActiveViewBuf->GetBindlessIndex();
        PC.SrcResBufIdx      = CurrResBuf->GetBindlessIndex();
        PC.DstResBufIdx      = TempResBuf->GetBindlessIndex();
        PC.CurrDNIdx         = Ctx.GetTexture(CurrDNH)->GetBindlessIndex();
        PC.DepthIdx          = Ctx.GetTexture(GBuffer.SceneDepth)->GetBindlessIndex();
        PC.NearestSamplerIdx = NearestClampSampler->GetBindlessIndex();
        PC.SearchRadiusPx    = SpatialRadiusPx;
        PC.PassSeed          = 1u;
        PC.HiZIdx            = bHasHiZ ? Ctx.GetTexture(HiZHandle)->GetBindlessIndex() : PC.DepthIdx;
        PC.bHasHiZ           = bHasHiZ ? 1u : 0u;
        Cmd.SetPushConstants(&PC, sizeof(PC));
        Cmd.Dispatch(GroupsX, GroupsY, 1);
    }, /*bNeverCull=*/true);

    // 3b. Optional 2nd spatial reuse pass when running full-res 1:1 for unified NGX DLRR
    //     (reuses InitResH as ping-pong output so pure temporal history CurrResH stays untouched)
    FRDGBufferHandle FinalResH = TempResH;
    FRHIBufferRef FinalResBuf  = TempResBuf;
    if (bFullResolution && Div == 1u)
    {
        Builder.AddPass("ReSTIRGI_SpatialReuse_1", SpatialReads, {},
            { { TempResH, ERHIAccess::SRVCompute } },
            { { InitResH, ERHIAccess::UAVCompute } },
            [this, ActiveViewBuf, GBuffer, HiZHandle, bHasHiZ, TempResBuf, InitResBuf, CurrDNH, GroupsX, GroupsY](FRDGPassExecuteContext& Ctx)
        {
            auto& Cmd = Ctx.RHICmdList;
            Cmd.SetComputePipeline(SpatialPSO);
            FReSTIRSpatialPC PC{};
            PC.ViewBufIdx        = ActiveViewBuf->GetBindlessIndex();
            PC.SrcResBufIdx      = TempResBuf->GetBindlessIndex();
            PC.DstResBufIdx      = InitResBuf->GetBindlessIndex();
            PC.CurrDNIdx         = Ctx.GetTexture(CurrDNH)->GetBindlessIndex();
            PC.DepthIdx          = Ctx.GetTexture(GBuffer.SceneDepth)->GetBindlessIndex();
            PC.NearestSamplerIdx = NearestClampSampler->GetBindlessIndex();
            PC.SearchRadiusPx    = 6u;
            PC.PassSeed          = 2u;
            PC.HiZIdx            = bHasHiZ ? Ctx.GetTexture(HiZHandle)->GetBindlessIndex() : PC.DepthIdx;
            PC.bHasHiZ           = bHasHiZ ? 1u : 0u;
            Cmd.SetPushConstants(&PC, sizeof(PC));
            Cmd.Dispatch(GroupsX, GroupsY, 1);
        }, /*bNeverCull=*/true);
        FinalResH   = InitResH;
        FinalResBuf = InitResBuf;
    }

    // 4. Trace-resolution resolve + sub-pixel phase-aware full-res Joint Bilateral Upsampler (when Div > 1)
    FRDGTextureHandle TraceIrrTex = bNeedUpsample ? Builder.CreateTexture("ReSTIRGI_TraceIrr", TraceDesc) : OutputTex;
    TArray<FRDGTextureUsage> ResolveReads = {
        { CurrDNH, ERHIAccess::SRVCompute }
    };
    Builder.AddPass("ReSTIRGI_Resolve", ResolveReads, { { TraceIrrTex, ERHIAccess::UAVCompute } },
        { { FinalResH, ERHIAccess::SRVCompute } }, {},
        [this, ActiveViewBuf, FinalResBuf, CurrDNH, TraceIrrTex, GroupsX, GroupsY](FRDGPassExecuteContext& Ctx)
    {
        auto& Cmd = Ctx.RHICmdList;
        Cmd.SetComputePipeline(ResolvePSO);

        FReSTIRResolvePC PC{};
        PC.ViewBufIdx   = ActiveViewBuf->GetBindlessIndex();
        PC.ResBufIdx    = FinalResBuf->GetBindlessIndex();
        PC.CurrDNIdx    = Ctx.GetTexture(CurrDNH)->GetBindlessIndex();
        PC.OutIrrUavIdx = Ctx.GetTexture(TraceIrrTex)->GetBindlessUAVIndex();

        Cmd.SetPushConstants(&PC, sizeof(PC));
        Cmd.Dispatch(GroupsX, GroupsY, 1);
    });

    if (bNeedUpsample)
    {
        const uint32 FullGroupsX = (FullW + 7u) / 8u;
        const uint32 FullGroupsY = (FullH + 7u) / 8u;
        Builder.AddPass(
            "ReSTIRGI_BilateralUpsample",
            {
                { TraceIrrTex,        ERHIAccess::SRVCompute },
                { CurrDNH,            ERHIAccess::SRVCompute },
                { GBuffer.SceneDepth, ERHIAccess::SRVCompute },
                { GBuffer.GBufferB,   ERHIAccess::SRVCompute }
            },
            { { OutputTex, ERHIAccess::UAVCompute } },
            [this, ActiveViewBuf, TraceIrrTex, CurrDNH, GBuffer, OutputTex, FullGroupsX, FullGroupsY](FRDGPassExecuteContext& Ctx)
            {
                auto& Cmd = Ctx.RHICmdList;
                Cmd.SetComputePipeline(UpsamplePSO);
                FReSTIRUpsamplePC UPC{};
                UPC.ViewBufIdx       = ActiveViewBuf->GetBindlessIndex();
                UPC.TraceIrrIdx      = Ctx.GetTexture(TraceIrrTex)->GetBindlessIndex();
                UPC.CurrDNIdx        = Ctx.GetTexture(CurrDNH)->GetBindlessIndex();
                UPC.FullDepthIdx     = Ctx.GetTexture(GBuffer.SceneDepth)->GetBindlessIndex();
                UPC.FullGBufferBIdx  = Ctx.GetTexture(GBuffer.GBufferB)->GetBindlessIndex();
                UPC.OutFullIrrUavIdx = Ctx.GetTexture(OutputTex)->GetBindlessUAVIndex();
                Cmd.SetPushConstants(&UPC, sizeof(UPC));
                Cmd.Dispatch(FullGroupsX, FullGroupsY, 1u);
            });
    }

    if (bSHARCReady)
    {
        const uint32 TotalHalfPx = HalfW * HalfH;
        TArray<FRDGBufferUsage> InjectWrites = {
            { SHARCTableH, ERHIAccess::UAVCompute },
            { SHARCAccumH, ERHIAccess::UAVCompute }
        };
        if (bSH1Active)
        {
            InjectWrites.push_back({ SHARCSH1PayH, ERHIAccess::UAVCompute });
            InjectWrites.push_back({ SHARCSH1AccH, ERHIAccess::UAVCompute });
        }
        Builder.AddPass(
            "ReSTIRGI_SHARCInject",
            {}, {},
            { { RawSHARCH, ERHIAccess::SRVCompute } },
            InjectWrites,
            [this, SHARCUBuf, TotalHalfPx, bSH1Active](FRDGPassExecuteContext& Ctx)
            {
                auto& Cmd = Ctx.RHICmdList;
                struct FSHARCPC
                {
                    uint32 SHARCUniformBufIdx;
                    uint32 SHARCTableUavBufIdx;
                    uint32 SrcReservoirBufIdx;
                    uint32 SHARCAccumUavBufIdx;
                    uint32 SHARCSH1PayloadUavIdx;
                    uint32 ReservoirCount;
                    uint32 SampleStride;
                    uint32 SHARCSH1AccumUavIdx;
                } SPC{};
                SPC.SHARCUniformBufIdx    = SHARCUBuf->GetBindlessIndex();
                SPC.SHARCTableUavBufIdx   = SHARCTableBuffer->GetBindlessIndex();
                SPC.SrcReservoirBufIdx    = RawSHARCReservoirBuf->GetBindlessIndex();
                SPC.SHARCAccumUavBufIdx   = SHARCAccumBuffer->GetBindlessIndex();
                SPC.SHARCSH1PayloadUavIdx = bSH1Active ? SHARCSH1PayloadBuffer->GetBindlessIndex() : UINT32_MAX;
                SPC.ReservoirCount        = TotalHalfPx;
                SPC.SampleStride          = 4u;
                SPC.SHARCSH1AccumUavIdx   = bSH1Active ? SHARCSH1AccumBuffer->GetBindlessIndex()   : UINT32_MAX;

                // Stage 1: Race-free 4x InterlockedAdd fixed-point radiance + sample count accumulation
                Cmd.SetComputePipeline(SHARCInjectPSO);
                Cmd.SetPushConstants(&SPC, sizeof(SPC));
                Cmd.Dispatch((TotalHalfPx + 63u) / 64u, 1u, 1u);

                // Stage 2: Deterministic RGB9E5 packing & temporal hysteresis resolve over 65,536 world slots
                Cmd.RHIMemoryBarrier(ERHIAccess::UAVCompute, ERHIAccess::UAVCompute);
                Cmd.SetComputePipeline(SHARCResolvePSO);
                Cmd.SetPushConstants(&SPC, sizeof(SPC));
                Cmd.Dispatch(65536u / 64u, 1u, 1u);
            });
    }

    PrevFrameInvViewProj = View.InvViewProjMatrix;
    PrevFrameNearZ       = View.NearZ;
    PrevFrameFullW       = FullW;
    PrevFrameFullH       = FullH;
    PrevFrameCounter     = CurrFrame;
    HistoryReadIdx = CurrIdx;
    bHasHistory = true;
    return OutputTex;
}
