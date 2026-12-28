#include "ReSTIRGIPass.h"
#include "DynamicRHI.h"
#include "ShaderCompiler.h"

namespace
{
    constexpr uint32 GReservoirStrideBytes = 64u;

    struct FReSTIRViewUniformGPU
    {
        float ViewProj[16];      //   0..63
        float InvViewProj[16];   //  64..127
        float PrevViewProj[16];  // 128..191
        float CameraPos[3];      // 192..203
        float NearZ;             // 204..207
        float FarZ;              // 208..211
        uint32 FullW;            // 212..215
        uint32 FullH;            // 216..219
        uint32 HalfW;            // 220..223
        uint32 HalfH;            // 224..227
        uint32 FrameIdx;         // 228..231
        uint32 RaySteps;         // 232..235
        float RayRadiusCm;       // 236..239
        float ThicknessCm;       // 240..243
        uint32 bHasHiZ;          // 244..247
        uint32 bHasPrevColor;    // 248..251
        uint32 Pad;              // 252..255
    };
    static_assert(sizeof(FReSTIRViewUniformGPU) == 256, "FReSTIRViewUniformGPU must be 256 bytes");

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
        uint32 Pad0;
        uint32 Pad1;
        uint32 Pad2;
    };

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
        uint32 Pad0;
        uint32 Pad1;
        uint32 Pad2;
    };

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
    };

    struct FReSTIRResolvePC
    {
        uint32 ViewBufIdx;
        uint32 ResBufIdx;
        uint32 CurrDNIdx;
        uint32 PrevDNIdx;
        uint32 MotionVecIdx;
        uint32 PrevFinalIdx;
        uint32 LinearSamplerIdx;
        uint32 NearestSamplerIdx;
        uint32 OutCurrFinalUavIdx;
        uint32 bHasHistory;
        uint32 Pad0;
        uint32 Pad1;
    };

    struct FReSTIRAtrousPC
    {
        uint32 ViewBufIdx;
        uint32 SrcTexIdx;
        uint32 CurrDNIdx;
        uint32 OutTexUavIdx;
        uint32 StepSize;
        uint32 Pad0;
        uint32 Pad1;
        uint32 Pad2;
    };
}

FReSTIRGIPass::FReSTIRGIPass()
{
    Desc.TypeName = "ReSTIRGIPass";
    Desc.StageId = "GlobalIllumination";
    Desc.DisplayName = LOCTEXT("Pass_ReSTIRGI", "全局光照: ReSTIR GI (时空重采样)");
    Desc.Category = LOCTEXT("Cat_GI", "全局光照");
    Desc.BriefDescription = LOCTEXT("Pass_ReSTIRGI_Brief",
        "半分辨率屏幕空间时空蓄水池重要性重采样全局光照（RIS + 时域复用 + 2 轮带可见性与几何 Jacobian 的空间复用 + 时域稳帧与 3 轮边缘保持滤波），在小面积自发光光源与复杂间接反弹下显著降低方差。");
    Desc.Inputs = {
        { "SceneDepth",        LOCTEXT("Pin_Depth", "场景深度 (D32F)"),         LOCTEXT("Pin_Depth_D", "反向 Z 深度"), EPassPinDirection::Input, EPassResourceKind::Texture2D, EPixelFormat::D32_SFLOAT },
        { "HiZPyramid",        LOCTEXT("Pin_HiZ", "Hi-Z 深度金字塔"),           LOCTEXT("Pin_HiZ_D", "可选粗粒度遮挡加速"), EPassPinDirection::Input, EPassResourceKind::Texture2D, EPixelFormat::R32_SFLOAT, 0.5f },
        { "GBufferB",          LOCTEXT("Pin_GBB", "法线/粗糙度 (GBufferB)"),    LOCTEXT("Pin_GBB_D", "八面体法线与粗糙度"), EPassPinDirection::Input, EPassResourceKind::Texture2D, EPixelFormat::R16G16B16A16_UNORM },
        { "MotionVector",      LOCTEXT("Pin_MV", "运动向量"),                   LOCTEXT("Pin_MV_D", "屏幕空间速度场"), EPassPinDirection::Input, EPassResourceKind::Texture2D, EPixelFormat::R16G16_SFLOAT },
        { "PrevSceneColorHDR", LOCTEXT("Pin_PrevHDR", "上帧光照颜色"),          LOCTEXT("Pin_PrevHDR_D", "用于多弹射能量反馈"), EPassPinDirection::Input, EPassResourceKind::Texture2D, EPixelFormat::R16G16B16A16_SFLOAT }
    };
    Desc.Outputs = {
        { "ReSTIRGIIrradiance", LOCTEXT("Pin_ReSTIRGI", "ReSTIR GI 间接辐照度"), LOCTEXT("Pin_ReSTIRGI_D", "RGB=间接辐照度, A=置信度"), EPassPinDirection::Output, EPassResourceKind::Texture2D, EPixelFormat::R16G16B16A16_SFLOAT, 0.5f }
    };
    Desc.PrivateResources = {
        { "ReservoirHistory[2]",   LOCTEXT("Res_ReSTIR_Res", "乒乓历史蓄水池"),   EPassResourceKind::Buffer,    "半分辨率 64B/px ×2",  0, 16 * 1024 * 1024, true },
        { "DepthNormalHistory[2]", LOCTEXT("Res_ReSTIR_DN",  "乒乓历史深度法线"), EPassResourceKind::Texture2D, "半分辨率 RGBA16F ×2", 0,  8 * 1024 * 1024, true },
        { "FinalHistory[2]",       LOCTEXT("Res_ReSTIR_FH",  "乒乓输出历史缓冲"), EPassResourceKind::Texture2D, "半分辨率 RGBA16F ×2", 0,  8 * 1024 * 1024, true }
    };
}

FPassMemoryFootprint FReSTIRGIPass::GetMemoryFootprint(const FIntPoint& ViewportSize) const
{
    const uint64 HalfW = static_cast<uint64>(std::max(1, ViewportSize.X / 2));
    const uint64 HalfH = static_cast<uint64>(std::max(1, ViewportSize.Y / 2));
    const uint64 HalfPixels = HalfW * HalfH;
    FPassMemoryFootprint FP;
    FP.CpuPersistentBytes = 0;
    FP.GpuPersistentBytes = HalfPixels * (GReservoirStrideBytes * 4ull + 8ull * 4ull)
                          + GMaxFramesInFlight * sizeof(FReSTIRViewUniformGPU);
    FP.GpuTransientEstBytes = HalfPixels * (8ull * 2ull);
    return FP;
}

bool FReSTIRGIPass::Initialize(FDynamicRHI& RHI)
{
    LinearClampSampler  = RHI.CreateSampler({ ESamplerFilter::Linear,  ESamplerAddressMode::ClampToEdge, 1.0f });
    NearestClampSampler = RHI.CreateSampler({ ESamplerFilter::Nearest, ESamplerAddressMode::ClampToEdge, 1.0f });

    auto& SCM = FShaderCompilerManager::Get();
    auto LoadCS = [&](const char* Path, const char* Entry, const char* DebugName) -> FRHIComputePipelineStateRef
    {
        auto Out = SCM.CompileShader({ Path, Entry, EShaderFrequency::Compute });
        if (!Out.bSuccess) return nullptr;
        auto Shader = RHI.CreateShader(EShaderFrequency::Compute, Out.SpirvBytes, Entry, DebugName);
        if (!Shader) return nullptr;
        return RHI.CreateComputePipelineState(Shader, DebugName);
    };

    InitialPSO  = LoadCS("/Features/GlobalIllumination/ReSTIRGI/ReSTIRGIInitial.usf",  "MainCS",    "ReSTIRGI_InitialPSO");
    TemporalPSO = LoadCS("/Features/GlobalIllumination/ReSTIRGI/ReSTIRGITemporal.usf", "MainCS",    "ReSTIRGI_TemporalPSO");
    SpatialPSO  = LoadCS("/Features/GlobalIllumination/ReSTIRGI/ReSTIRGISpatial.usf",  "MainCS",    "ReSTIRGI_SpatialPSO");
    ResolvePSO  = LoadCS("/Features/GlobalIllumination/ReSTIRGI/ReSTIRGIDenoise.usf",  "ResolveCS", "ReSTIRGI_ResolvePSO");
    DenoisePSO  = LoadCS("/Features/GlobalIllumination/ReSTIRGI/ReSTIRGIAtrous.usf",   "MainCS",    "ReSTIRGI_AtrousPSO");

    for (uint32 i = 0; i < GMaxFramesInFlight; ++i)
    {
        FRHIBufferDesc UDesc;
        UDesc.SizeBytes = sizeof(FReSTIRViewUniformGPU);
        UDesc.Stride = 16;
        UDesc.Usage = EBufferUsageFlags::StorageBuffer | EBufferUsageFlags::CpuVisible;
        UDesc.DebugName = "ReSTIRGI_ViewUniform_" + std::to_string(i);
        ViewBuffers[i] = RHI.CreateBuffer(UDesc, nullptr);
    }

    return LinearClampSampler && NearestClampSampler &&
           InitialPSO && TemporalPSO && SpatialPSO && ResolvePSO && DenoisePSO;
}

void FReSTIRGIPass::ResetHistoryResources()
{
    for (uint32 i = 0; i < 2; ++i)
    {
        ReservoirHistory[i].reset();
        DepthNormalHistory[i].reset();
        FinalHistory[i].reset();
        bHistoryInitialized[i] = false;
    }
    InitReservoirBuf.reset();
    TempReservoirBuf.reset();
    CachedHalfSize = { 0, 0 };
    HistoryReadIdx = 0;
    bHasHistory = false;
}

void FReSTIRGIPass::Shutdown()
{
    ResetHistoryResources();
    for (uint32 i = 0; i < GMaxFramesInFlight; ++i)
    {
        ViewBuffers[i].reset();
    }
    InitialPSO.reset();
    TemporalPSO.reset();
    SpatialPSO.reset();
    ResolvePSO.reset();
    DenoisePSO.reset();
    LinearClampSampler.reset();
    NearestClampSampler.reset();
}

bool FReSTIRGIPass::EnsureHistoryResources(FDynamicRHI& RHI, uint32 HalfW, uint32 HalfH)
{
    if (CachedHalfSize.X == static_cast<int32>(HalfW) &&
        CachedHalfSize.Y == static_cast<int32>(HalfH) &&
        ReservoirHistory[0] && InitReservoirBuf && TempReservoirBuf && DepthNormalHistory[0] && FinalHistory[0])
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
        TexDesc.Format = EPixelFormat::R16G16B16A16_SFLOAT;
        TexDesc.Usage = HistTexFlags;

        TexDesc.DebugName = "ReSTIRGI_DepthNormHist_" + std::to_string(i);
        DepthNormalHistory[i] = RHI.CreateTexture2D(TexDesc, nullptr, 0);

        TexDesc.DebugName = "ReSTIRGI_FinalHist_" + std::to_string(i);
        FinalHistory[i] = RHI.CreateTexture2D(TexDesc, nullptr, 0);

        bHistoryInitialized[i] = false;
    }

    CachedHalfSize = { static_cast<int32>(HalfW), static_cast<int32>(HalfH) };
    HistoryReadIdx = 0;
    bHasHistory = false;
    return ReservoirHistory[0] && InitReservoirBuf && TempReservoirBuf && DepthNormalHistory[0] && FinalHistory[0];
}

FRDGTextureHandle FReSTIRGIPass::AddToRDG(
    FRDGBuilder& Builder,
    const FGBufferTargets& GBuffer,
    FRDGTextureHandle HiZHandle,
    FRDGTextureHandle PrevSceneColorHDR,
    const FSceneView& View,
    uint64 FrameIndex,
    bool bRunInternalDenoise)
{
    const uint32 FullW = static_cast<uint32>(std::max(1, View.ViewportSize.X));
    const uint32 FullH = static_cast<uint32>(std::max(1, View.ViewportSize.Y));
    const uint32 HalfW = std::max(1u, FullW / 2u);
    const uint32 HalfH = std::max(1u, FullH / 2u);

    const ETextureUsageFlags UavFlags = ETextureUsageFlags::Storage | ETextureUsageFlags::Sampled;
    FRHITextureDesc HalfDesc{ HalfW, HalfH, 1, 1, EPixelFormat::R16G16B16A16_SFLOAT, UavFlags };
    FRDGTextureHandle OutputTex  = Builder.CreateTexture("ReSTIRGIIrradiance", HalfDesc);
    FRDGTextureHandle DenoiseTmp = Builder.CreateTexture("ReSTIRGI_DenoiseTmp", HalfDesc);

    if (!GDynamicRHI || !InitialPSO || !EnsureHistoryResources(*GDynamicRHI, HalfW, HalfH))
    {
        return OutputTex;
    }

    const uint32 PrevIdx = HistoryReadIdx;
    const uint32 CurrIdx = 1u - HistoryReadIdx;
    const uint32 Slot = static_cast<uint32>(FrameIndex % GMaxFramesInFlight);
    FrameSlot = Slot;
    const uint32 CurrFrame = (FrameIndex > 0) ? static_cast<uint32>(FrameIndex) : FrameCounter++;

    FRHIBufferRef ActiveViewBuf = ViewBuffers[Slot];
    FRHIBufferRef InitResBuf    = InitReservoirBuf;
    FRHIBufferRef TempResBuf    = TempReservoirBuf;
    FRHIBufferRef PrevResBuf    = ReservoirHistory[PrevIdx];
    FRHIBufferRef CurrResBuf    = ReservoirHistory[CurrIdx];

    const bool bCanUseHist = bHasHistory && bHistoryInitialized[PrevIdx];
    const bool bHasHiZ = HiZHandle.IsValid();
    const bool bHasPrevColor = PrevSceneColorHDR.IsValid();

    FReSTIRViewUniformGPU ViewData{};
    std::memcpy(ViewData.ViewProj, View.ViewProjMatrix.Data(), 64);
    std::memcpy(ViewData.InvViewProj, View.InvViewProjMatrix.Data(), 64);
    std::memcpy(ViewData.PrevViewProj, View.PrevViewProjMatrix.Data(), 64);
    ViewData.CameraPos[0] = View.CameraPosition.X;
    ViewData.CameraPos[1] = View.CameraPosition.Y;
    ViewData.CameraPos[2] = View.CameraPosition.Z;
    ViewData.NearZ = View.NearZ;
    ViewData.FarZ = View.FarZ;
    ViewData.FullW = FullW;
    ViewData.FullH = FullH;
    ViewData.HalfW = HalfW;
    ViewData.HalfH = HalfH;
    ViewData.FrameIdx = CurrFrame;
    ViewData.RaySteps = std::clamp(RaySteps, 8u, 32u);
    ViewData.RayRadiusCm = std::max(50.0f, RayRadiusCm);
    ViewData.ThicknessCm = std::max(10.0f, ThicknessCm);
    ViewData.bHasHiZ = bHasHiZ ? 1u : 0u;
    ViewData.bHasPrevColor = bHasPrevColor ? 1u : 0u;

    FRDGTextureHandle CurrDNH = Builder.RegisterExternalTexture(
        "ReSTIRGI_CurrDN", DepthNormalHistory[CurrIdx], bHistoryInitialized[CurrIdx] ? ERHIAccess::SRVCompute : ERHIAccess::Unknown);
    FRDGTextureHandle CurrFinalH = Builder.RegisterExternalTexture(
        "ReSTIRGI_CurrFinal", FinalHistory[CurrIdx], bHistoryInitialized[CurrIdx] ? ERHIAccess::SRVCompute : ERHIAccess::Unknown);
    Builder.QueueTextureExtraction(CurrDNH, ERHIAccess::SRVCompute);
    Builder.QueueTextureExtraction(CurrFinalH, ERHIAccess::SRVCompute);
    bHistoryInitialized[CurrIdx] = true;

    FRDGTextureHandle PrevDNH;
    FRDGTextureHandle PrevFinalH;
    if (bCanUseHist)
    {
        PrevDNH    = Builder.RegisterExternalTexture("ReSTIRGI_PrevDN",    DepthNormalHistory[PrevIdx], ERHIAccess::SRVCompute);
        PrevFinalH = Builder.RegisterExternalTexture("ReSTIRGI_PrevFinal", FinalHistory[PrevIdx],       ERHIAccess::SRVCompute);
    }

    const uint32 GroupsX = (HalfW + 7u) / 8u;
    const uint32 GroupsY = (HalfH + 7u) / 8u;

    // Register ReSTIR reservoir buffers as first-class RDG resources for automatic RAW/WAW/WAR barriers
    FRDGBufferHandle InitResH = Builder.RegisterExternalBuffer("ReSTIRGI_InitRes", InitResBuf, ERHIAccess::UAVCompute);
    FRDGBufferHandle TempResH = Builder.RegisterExternalBuffer("ReSTIRGI_TempRes", TempResBuf, ERHIAccess::UAVCompute);
    FRDGBufferHandle CurrResH = Builder.RegisterExternalBuffer("ReSTIRGI_CurrRes", CurrResBuf, ERHIAccess::UAVCompute);
    FRDGBufferHandle PrevResH = (PrevResBuf == CurrResBuf)
        ? CurrResH
        : Builder.RegisterExternalBuffer("ReSTIRGI_PrevRes", PrevResBuf, ERHIAccess::SRVCompute);

    // 1. Initial candidate sampling (RIS)
    TArray<FRDGTextureUsage> InitReads = {
        { GBuffer.SceneDepth, ERHIAccess::SRVCompute },
        { GBuffer.GBufferB,   ERHIAccess::SRVCompute }
    };
    if (bHasHiZ)       InitReads.push_back({ HiZHandle, ERHIAccess::SRVCompute });
    if (bHasPrevColor) InitReads.push_back({ PrevSceneColorHDR, ERHIAccess::SRVCompute });

    Builder.AddPass("ReSTIRGI_InitialSample", InitReads, { { CurrDNH, ERHIAccess::UAVCompute } },
        {}, { { InitResH, ERHIAccess::UAVCompute } },
        [this, ActiveViewBuf, ViewData, GBuffer, HiZHandle, PrevSceneColorHDR, InitResBuf, CurrDNH, bHasHiZ, bHasPrevColor, GroupsX, GroupsY](FRDGPassExecuteContext& Ctx)
    {
        auto& Cmd = Ctx.RHICmdList;
        Cmd.UpdateBuffer(ActiveViewBuf, &ViewData, sizeof(ViewData));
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

        Cmd.SetPushConstants(&PC, sizeof(PC));
        Cmd.Dispatch(GroupsX, GroupsY, 1);
    });

    // 2. Temporal reuse
    TArray<FRDGTextureUsage> TempReads = {
        { GBuffer.MotionVector, ERHIAccess::SRVCompute },
        { CurrDNH,              ERHIAccess::SRVCompute }
    };
    if (bCanUseHist) TempReads.push_back({ PrevDNH, ERHIAccess::SRVCompute });

    Builder.AddPass("ReSTIRGI_TemporalReuse", TempReads, {},
        { { InitResH, ERHIAccess::SRVCompute }, { PrevResH, ERHIAccess::SRVCompute } },
        { { TempResH, ERHIAccess::UAVCompute } },
        [this, ActiveViewBuf, GBuffer, InitResBuf, PrevResBuf, TempResBuf, CurrDNH, PrevDNH, bCanUseHist, GroupsX, GroupsY](FRDGPassExecuteContext& Ctx)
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
        PC.OutResBufIdx      = TempResBuf->GetBindlessIndex();
        PC.bHasHistory       = bCanUseHist ? 1u : 0u;

        Cmd.SetPushConstants(&PC, sizeof(PC));
        Cmd.Dispatch(GroupsX, GroupsY, 1);
    }, /*bNeverCull=*/true);

    // 3. Spatial reuse (2 iterations: 24px -> 12px) writing final reservoirs into CurrResBuf for next frame
    TArray<FRDGTextureUsage> SpatialReads = {
        { CurrDNH,            ERHIAccess::SRVCompute },
        { GBuffer.SceneDepth, ERHIAccess::SRVCompute }
    };
    Builder.AddPass("ReSTIRGI_SpatialReuse_0", SpatialReads, {},
        { { TempResH, ERHIAccess::SRVCompute } },
        { { InitResH, ERHIAccess::UAVCompute } },
        [this, ActiveViewBuf, GBuffer, TempResBuf, InitResBuf, CurrDNH, GroupsX, GroupsY](FRDGPassExecuteContext& Ctx)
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
        PC.SearchRadiusPx    = 24u;
        PC.PassSeed          = 1u;
        Cmd.SetPushConstants(&PC, sizeof(PC));
        Cmd.Dispatch(GroupsX, GroupsY, 1);
    }, /*bNeverCull=*/true);

    Builder.AddPass("ReSTIRGI_SpatialReuse_1", SpatialReads, {},
        { { InitResH, ERHIAccess::SRVCompute } },
        { { CurrResH, ERHIAccess::UAVCompute } },
        [this, ActiveViewBuf, GBuffer, InitResBuf, CurrResBuf, CurrDNH, GroupsX, GroupsY](FRDGPassExecuteContext& Ctx)
    {
        auto& Cmd = Ctx.RHICmdList;
        Cmd.SetComputePipeline(SpatialPSO);
        FReSTIRSpatialPC PC{};
        PC.ViewBufIdx        = ActiveViewBuf->GetBindlessIndex();
        PC.SrcResBufIdx      = InitResBuf->GetBindlessIndex();
        PC.DstResBufIdx      = CurrResBuf->GetBindlessIndex();
        PC.CurrDNIdx         = Ctx.GetTexture(CurrDNH)->GetBindlessIndex();
        PC.DepthIdx          = Ctx.GetTexture(GBuffer.SceneDepth)->GetBindlessIndex();
        PC.NearestSamplerIdx = NearestClampSampler->GetBindlessIndex();
        PC.SearchRadiusPx    = 12u;
        PC.PassSeed          = 2u;
        Cmd.SetPushConstants(&PC, sizeof(PC));
        Cmd.Dispatch(GroupsX, GroupsY, 1);
    }, /*bNeverCull=*/true);

    // 4. Final resolve + gentle temporal EMA
    TArray<FRDGTextureUsage> ResolveReads = {
        { CurrDNH,              ERHIAccess::SRVCompute },
        { GBuffer.MotionVector, ERHIAccess::SRVCompute }
    };
    if (bCanUseHist)
    {
        ResolveReads.push_back({ PrevDNH, ERHIAccess::SRVCompute });
        ResolveReads.push_back({ PrevFinalH, ERHIAccess::SRVCompute });
    }
    Builder.AddPass("ReSTIRGI_Resolve", ResolveReads, { { CurrFinalH, ERHIAccess::UAVCompute } },
        { { CurrResH, ERHIAccess::SRVCompute } }, {},
        [this, ActiveViewBuf, GBuffer, CurrResBuf, CurrDNH, PrevDNH, PrevFinalH, CurrFinalH, bCanUseHist, bRunInternalDenoise, GroupsX, GroupsY](FRDGPassExecuteContext& Ctx)
    {
        auto& Cmd = Ctx.RHICmdList;
        Cmd.SetComputePipeline(ResolvePSO);

        FReSTIRResolvePC PC{};
        PC.ViewBufIdx         = ActiveViewBuf->GetBindlessIndex();
        PC.ResBufIdx          = CurrResBuf->GetBindlessIndex();
        PC.CurrDNIdx          = Ctx.GetTexture(CurrDNH)->GetBindlessIndex();
        PC.PrevDNIdx          = (bRunInternalDenoise && bCanUseHist) ? Ctx.GetTexture(PrevDNH)->GetBindlessIndex() : PC.CurrDNIdx;
        PC.MotionVecIdx       = Ctx.GetTexture(GBuffer.MotionVector)->GetBindlessIndex();
        PC.PrevFinalIdx       = (bRunInternalDenoise && bCanUseHist) ? Ctx.GetTexture(PrevFinalH)->GetBindlessIndex() : PC.CurrDNIdx;
        PC.LinearSamplerIdx   = LinearClampSampler->GetBindlessIndex();
        PC.NearestSamplerIdx  = NearestClampSampler->GetBindlessIndex();
        PC.OutCurrFinalUavIdx = Ctx.GetTexture(CurrFinalH)->GetBindlessUAVIndex();
        PC.bHasHistory        = (bRunInternalDenoise && bCanUseHist) ? 1u : 0u;

        Cmd.SetPushConstants(&PC, sizeof(PC));
        Cmd.Dispatch(GroupsX, GroupsY, 1);
    });

    HistoryReadIdx = CurrIdx;
    bHasHistory = true;

    if (!bRunInternalDenoise)
    {
        return CurrFinalH;
    }

    // 5. 3-pass edge-avoiding A-Trous spatial denoise (step = 1, 2, 4)
    auto AddAtrous = [&](const char* Name, FRDGTextureHandle Src, FRDGTextureHandle Dst, uint32 Step)
    {
        Builder.AddPass(Name,
            { { Src, ERHIAccess::SRVCompute }, { CurrDNH, ERHIAccess::SRVCompute } },
            { { Dst, ERHIAccess::UAVCompute } },
            [this, ActiveViewBuf, Src, Dst, CurrDNH, Step, GroupsX, GroupsY](FRDGPassExecuteContext& Ctx)
        {
            auto& Cmd = Ctx.RHICmdList;
            Cmd.SetComputePipeline(DenoisePSO);
            FReSTIRAtrousPC PC{};
            PC.ViewBufIdx   = ActiveViewBuf->GetBindlessIndex();
            PC.SrcTexIdx    = Ctx.GetTexture(Src)->GetBindlessIndex();
            PC.CurrDNIdx    = Ctx.GetTexture(CurrDNH)->GetBindlessIndex();
            PC.OutTexUavIdx = Ctx.GetTexture(Dst)->GetBindlessUAVIndex();
            PC.StepSize     = Step;
            Cmd.SetPushConstants(&PC, sizeof(PC));
            Cmd.Dispatch(GroupsX, GroupsY, 1);
        });
    };
    AddAtrous("ReSTIRGI_Atrous_0", CurrFinalH, DenoiseTmp, 1u);
    AddAtrous("ReSTIRGI_Atrous_1", DenoiseTmp, OutputTex,  2u);
    AddAtrous("ReSTIRGI_Atrous_2", OutputTex,  DenoiseTmp, 4u);
    return DenoiseTmp;
}
