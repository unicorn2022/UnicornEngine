#include "RayTracingDenoiserPass.h"
#include "DynamicRHI.h"
#include "ShaderCompiler.h"
#include "SharedGpuTypes.h"
#include <algorithm>

namespace
{
    struct FRTDenoiserTemporalPC
    {
        uint32 ViewBufIdx;
        uint32 InputHDRIdx;
        uint32 RawHDRIdx;
        uint32 GuideAlbedoIdx;
        uint32 GuideNormalDepthIdx;
        uint32 GuideEmissiveIdx;
        uint32 MotionVecIdx;
        uint32 PrevIllumIdx;
        uint32 PrevMomentsIdx;
        uint32 PrevNormalDepthIdx;
        uint32 AccumAlbedoUavIdx;
        uint32 AccumEmissiveUavIdx;
        uint32 OutIllumUavIdx;
        uint32 OutMomentsUavIdx;
        uint32 OutNormalDepthUavIdx;
        uint32 OutEffAlbedoUavIdx;
        uint32 OutEffEmissiveUavIdx;
        uint32 Pad0;
    };

    struct FRTDenoiserAtrousPC
    {
        uint32 ViewBufIdx;
        uint32 SrcIllumIdx;
        uint32 MomentsIdx;
        uint32 NormalDepthIdx;
        uint32 GuideAlbedoRoughIdx;
        uint32 EffAlbedoIdx;
        uint32 EffEmissiveIdx;
        uint32 InputHDRIdx;
        uint32 OutUavIdx;
        uint32 StepSize;
        uint32 bIsFinalPass;
        uint32 Pad0;
    };
}

FRayTracingSVGFDenoiserPass::FRayTracingSVGFDenoiserPass()
{
    Desc.TypeName = "RayTracingSVGFDenoiserPass";
    Desc.StageId = "RayTracingDenoiser";
    Desc.DisplayName = LOCTEXT("Pass_RT_SVGF", "光追降噪: 全分辨率 SVGF (AOV 解调 + 方差小波)");
    Desc.Category = LOCTEXT("Cat_PathTracing", "纯光追管线");
    Desc.BriefDescription = LOCTEXT("Pass_RT_SVGF_Brief",
        "全分辨率纯光追 SVGF 降噪器：静态渐进累积模式下直接以样本方差/N 引导无偏收敛（不叠加二次时域 EMA），配合同步累积的反照率/自发光解调；实时/动态模式下启用基于主击中运动向量的时域重投影、6σ 萤火虫柔抑制与多轮方差引导 À-Trous 边缘保持滤波。");
    Desc.Inputs = {
        { "InputHDR",       LOCTEXT("Pin_RTDN_In",  "输入 HDR"),          LOCTEXT("Pin_RTDN_In_D",  "来自累积或光追核心的线性 HDR"), EPassPinDirection::Input, EPassResourceKind::Texture2D, EPixelFormat::R16G16B16A16_SFLOAT },
        { "PathTracingHDR", LOCTEXT("Pin_RTDN_Raw", "单帧光追 HDR"),      LOCTEXT("Pin_RTDN_Raw_D", "用于在线方差统计的单帧样本"),     EPassPinDirection::Input, EPassResourceKind::Texture2D, EPixelFormat::R16G16B16A16_SFLOAT },
        { "PTGuideAlbedo",  LOCTEXT("Pin_RTDN_Alb", "反照率/粗糙度 AOV"), LOCTEXT("Pin_RTDN_Alb_D", "全分辨率主击中解调反照率"),       EPassPinDirection::Input, EPassResourceKind::Texture2D, EPixelFormat::R16G16B16A16_SFLOAT }
    };
    Desc.Outputs = {
        { "DenoisedHDR",    LOCTEXT("Pin_RTDN_Out", "降噪 HDR 输出"),     LOCTEXT("Pin_RTDN_Out_D", "全分辨率降噪后的线性 HDR 图像"),  EPassPinDirection::Output, EPassResourceKind::Texture2D, EPixelFormat::R16G16B16A16_SFLOAT }
    };
    Desc.PrivateResources = {
        { "RT_SVGF_HistIllum[2]",   LOCTEXT("Res_RTSVGF_I", "乒乓历史解调辐照度"), EPassResourceKind::Texture2D, "全分辨率 RGBA16F ×2", 0, 16 * 1024 * 1024, true },
        { "RT_SVGF_HistMom[2]",     LOCTEXT("Res_RTSVGF_M", "乒乓亮度矩 (FP32)"),  EPassResourceKind::Texture2D, "全分辨率 RGBA32F ×2", 0, 32 * 1024 * 1024, true },
        { "RT_SVGF_HistND[2]",      LOCTEXT("Res_RTSVGF_N", "乒乓历史法线深度"),   EPassResourceKind::Texture2D, "全分辨率 RGBA32F ×2", 0, 32 * 1024 * 1024, true },
        { "RT_SVGF_AccumGuides",    LOCTEXT("Res_RTSVGF_G", "累积反照率/自发光"),  EPassResourceKind::Texture2D, "全分辨率 RGBA32F ×2", 0, 32 * 1024 * 1024, true }
    };
}

FPassMemoryFootprint FRayTracingSVGFDenoiserPass::GetMemoryFootprint(const FIntPoint& ViewportSize) const
{
    const uint64 Pixels = static_cast<uint64>(std::max(1, ViewportSize.X)) * static_cast<uint64>(std::max(1, ViewportSize.Y));
    FPassMemoryFootprint FP;
    // HistIllum[2] (RGBA16F=8B) + HistMom[2] (RGBA32F=16B) + HistND[2] (RGBA32F=16B) + AccumAlb (16B) + AccumEm (16B)
    FP.GpuPersistentBytes = Pixels * (8ull * 2ull + 16ull * 2ull + 16ull * 2ull + 16ull * 2ull)
                          + GMaxFramesInFlight * sizeof(FRTDenoiserUniformGPU);
    // Transient ping-pong (RGBA16F*2) + EffAlbedo/EffEmissive (RGBA16F*2) + OutHDR (RGBA16F)
    FP.GpuTransientEstBytes = Pixels * 8ull * 5ull;
    return FP;
}

bool FRayTracingSVGFDenoiserPass::Initialize(FDynamicRHI& RHI)
{
    auto& SCM = FShaderCompilerManager::Get();
    auto LoadCS = [&](const char* Path, const char* DebugName) -> FRHIComputePipelineStateRef
    {
        auto Out = SCM.CompileShader({ Path, "MainCS", EShaderFrequency::Compute });
        if (!Out.bSuccess) return nullptr;
        auto Shader = RHI.CreateShader(EShaderFrequency::Compute, Out.SpirvBytes, "MainCS", DebugName);
        return Shader ? RHI.CreateComputePipelineState(Shader, DebugName) : nullptr;
    };

    TemporalPSO = LoadCS("/Features/PathTracing/RayTracingSVGFTemporal.usf", "RTSVGF_TemporalPSO");
    AtrousPSO   = LoadCS("/Features/PathTracing/RayTracingSVGFAtrous.usf",   "RTSVGF_AtrousPSO");

    for (uint32 i = 0; i < GMaxFramesInFlight; ++i)
    {
        FRHIBufferDesc UDesc;
        UDesc.SizeBytes = sizeof(FRTDenoiserUniformGPU);
        UDesc.Stride    = sizeof(FRTDenoiserUniformGPU);
        UDesc.Usage     = EBufferUsageFlags::StorageBuffer | EBufferUsageFlags::CpuVisible;
        UDesc.DebugName = "RTSVGF_Uniform_" + std::to_string(i);
        UniformBuffers[i] = RHI.CreateBuffer(UDesc, nullptr);
    }

    return TemporalPSO && AtrousPSO && UniformBuffers[0];
}

void FRayTracingSVGFDenoiserPass::ResetHistoryResources()
{
    for (uint32 i = 0; i < 2; ++i)
    {
        HistoryIllum[i].reset();
        HistoryMoments[i].reset();
        HistoryNormalDepth[i].reset();
        bHistoryInitialized[i] = false;
    }
    AccumGuideAlbedo.reset();
    AccumGuideEmissive.reset();
    bAccumGuidesInitialized = false;
    bAccumGuidesValid = false;
    LastExecutedFrameIndex = ~0ull;
    LastAccumFrameCount = 0u;
    CachedSize = { 0, 0 };
    HistoryReadIdx = 0;
    bHasHistory = false;
}

void FRayTracingSVGFDenoiserPass::Shutdown()
{
    ResetHistoryResources();
    for (uint32 i = 0; i < GMaxFramesInFlight; ++i)
    {
        UniformBuffers[i].reset();
    }
    AtrousPSO.reset();
    TemporalPSO.reset();
}

bool FRayTracingSVGFDenoiserPass::EnsureHistoryResources(FDynamicRHI& RHI, uint32 W, uint32 H)
{
    if (CachedSize.X == static_cast<int32>(W) && CachedSize.Y == static_cast<int32>(H) &&
        HistoryIllum[0] && HistoryIllum[1] &&
        HistoryMoments[0] && HistoryMoments[1] &&
        HistoryNormalDepth[0] && HistoryNormalDepth[1] &&
        AccumGuideAlbedo && AccumGuideEmissive)
    {
        return true;
    }

    ResetHistoryResources();
    const ETextureUsageFlags Flags = ETextureUsageFlags::Sampled | ETextureUsageFlags::Storage;
    for (uint32 i = 0; i < 2; ++i)
    {
        HistoryIllum[i] = RHI.CreateTexture2D(
            { W, H, 1, 1, EPixelFormat::R16G16B16A16_SFLOAT, Flags, "RTSVGF_IllumHist_" + std::to_string(i) }, nullptr, 0);
        HistoryMoments[i] = RHI.CreateTexture2D(
            { W, H, 1, 1, EPixelFormat::R32G32B32A32_SFLOAT, Flags, "RTSVGF_MomHist_" + std::to_string(i) }, nullptr, 0);
        HistoryNormalDepth[i] = RHI.CreateTexture2D(
            { W, H, 1, 1, EPixelFormat::R32G32B32A32_SFLOAT, Flags, "RTSVGF_NDHist_" + std::to_string(i) }, nullptr, 0);
        bHistoryInitialized[i] = false;
    }

    AccumGuideAlbedo = RHI.CreateTexture2D(
        { W, H, 1, 1, EPixelFormat::R32G32B32A32_SFLOAT, Flags, "RTSVGF_AccumAlbedo" }, nullptr, 0);
    AccumGuideEmissive = RHI.CreateTexture2D(
        { W, H, 1, 1, EPixelFormat::R32G32B32A32_SFLOAT, Flags, "RTSVGF_AccumEmissive" }, nullptr, 0);
    bAccumGuidesInitialized = false;

    CachedSize = { static_cast<int32>(W), static_cast<int32>(H) };
    HistoryReadIdx = 0;
    bHasHistory = false;
    return HistoryIllum[0] && HistoryMoments[0] && HistoryNormalDepth[0] && AccumGuideAlbedo && AccumGuideEmissive;
}

FRDGTextureHandle FRayTracingSVGFDenoiserPass::AddToRDG(
    FRDGBuilder& Builder,
    FRDGTextureHandle InputHDR,
    FRDGTextureHandle RawHDR,
    const FPathTracingGuides& Guides,
    const FSceneView& View,
    const FPTAccumState& AccumState,
    uint64 FrameIndex)
{
    if (!InputHDR.IsValid() || !RawHDR.IsValid() ||
        !Guides.AlbedoRoughness.IsValid() || !Guides.NormalDepth.IsValid() ||
        !Guides.Emissive.IsValid() || !Guides.MotionVector.IsValid() ||
        !GDynamicRHI || !TemporalPSO || !AtrousPSO)
    {
        return InputHDR;
    }

    const uint32 W = static_cast<uint32>(std::max(1, View.ViewportSize.X));
    const uint32 H = static_cast<uint32>(std::max(1, View.ViewportSize.Y));
    if (!EnsureHistoryResources(*GDynamicRHI, W, H))
    {
        return InputHDR;
    }

    const uint32 PrevIdx = HistoryReadIdx;
    const uint32 CurrIdx = 1u - HistoryReadIdx;
    const uint32 Slot = static_cast<uint32>(FrameIndex % GMaxFramesInFlight);
    FRHIBufferRef ActiveUB = UniformBuffers[Slot];

    // Effective unbiased sample count N for this frame (AccumulatedFrames is 0-based before increment)
    const uint32 EffectiveAccumN = AccumState.bActive ? (AccumState.FrameCount + 1u) : 0u;
    const bool bStaticAccumMode = (EffectiveAccumN >= 2u);
    const bool bContinuousFrame = (LastExecutedFrameIndex != ~0ull) && (FrameIndex == LastExecutedFrameIndex + 1ull);
    const bool bAccumReset = bStaticAccumMode && (EffectiveAccumN < LastAccumFrameCount);
    const bool bUsePrev = bHasHistory && bHistoryInitialized[PrevIdx] && bContinuousFrame && !bAccumReset;
    const bool bUseAccumGuides = bAccumGuidesValid && bAccumGuidesInitialized && bContinuousFrame && !bAccumReset && (bPrevDemodulateAlbedo == bDemodulateAlbedo);

    FRTDenoiserUniformGPU U{};
    U.ViewportW       = W;
    U.ViewportH       = H;
    U.AccumFrameCount = bStaticAccumMode ? EffectiveAccumN : 0u;
    U.Flags           = (bUsePrev ? 1u : 0u)
                      | (bEnableTemporal ? 2u : 0u)
                      | (bDemodulateAlbedo ? 4u : 0u)
                      | ((bStaticAccumMode && AccumState.bFrozen) ? 8u : 0u)
                      | (bFireflySuppression ? 16u : 0u)
                      | (bUseAccumGuides ? 32u : 0u);
    U.PhiColor        = std::clamp(PhiColor, 0.25f, 16.0f);
    U.PhiNormal       = std::clamp(PhiNormal, 8.0f, 512.0f);
    U.PhiDepth        = std::clamp(PhiDepth, 0.25f, 16.0f);
    U.MinPhiLum       = std::clamp(MinPhiLum, 0.005f, 1.0f);
    U.RoughnessWeight = std::clamp(RoughnessWeight, 0.02f, 1.0f);
    U.MaxHistLen      = std::clamp(MaxHistoryLength, 2.0f, 64.0f);

    const FRHITextureDesc HalfFDesc{ W, H, 1, 1, EPixelFormat::R16G16B16A16_SFLOAT,
        ETextureUsageFlags::Sampled | ETextureUsageFlags::Storage };
    FRDGTextureHandle EffAlbedo   = Builder.CreateTexture("RTSVGF_EffAlbedo",   HalfFDesc);
    FRDGTextureHandle EffEmissive = Builder.CreateTexture("RTSVGF_EffEmissive", HalfFDesc);
    FRDGTextureHandle OutHDR      = Builder.CreateTexture("DenoisedHDR",        HalfFDesc);

    FRDGTextureHandle CurrIllumH = Builder.RegisterExternalTexture(
        "RTSVGF_CurrIllum", HistoryIllum[CurrIdx], bHistoryInitialized[CurrIdx] ? ERHIAccess::SRVCompute : ERHIAccess::Unknown);
    FRDGTextureHandle CurrMomH   = Builder.RegisterExternalTexture(
        "RTSVGF_CurrMom",   HistoryMoments[CurrIdx], bHistoryInitialized[CurrIdx] ? ERHIAccess::SRVCompute : ERHIAccess::Unknown);
    FRDGTextureHandle CurrNDH    = Builder.RegisterExternalTexture(
        "RTSVGF_CurrND",    HistoryNormalDepth[CurrIdx], bHistoryInitialized[CurrIdx] ? ERHIAccess::SRVCompute : ERHIAccess::Unknown);
    Builder.QueueTextureExtraction(CurrIllumH, ERHIAccess::SRVCompute);
    Builder.QueueTextureExtraction(CurrMomH,   ERHIAccess::SRVCompute);
    Builder.QueueTextureExtraction(CurrNDH,    ERHIAccess::SRVCompute);
    bHistoryInitialized[CurrIdx] = true;

    FRDGTextureHandle AccumAlbH = Builder.RegisterExternalTexture(
        "RTSVGF_AccumAlb", AccumGuideAlbedo, bAccumGuidesInitialized ? ERHIAccess::UAVCompute : ERHIAccess::Unknown);
    FRDGTextureHandle AccumEmH  = Builder.RegisterExternalTexture(
        "RTSVGF_AccumEm",  AccumGuideEmissive, bAccumGuidesInitialized ? ERHIAccess::UAVCompute : ERHIAccess::Unknown);
    Builder.QueueTextureExtraction(AccumAlbH, ERHIAccess::UAVCompute);
    Builder.QueueTextureExtraction(AccumEmH,  ERHIAccess::UAVCompute);
    bAccumGuidesInitialized = true;

    FRDGTextureHandle PrevIllumH, PrevMomH, PrevNDH;
    if (bUsePrev)
    {
        PrevIllumH = Builder.RegisterExternalTexture("RTSVGF_PrevIllum", HistoryIllum[PrevIdx], ERHIAccess::SRVCompute);
        PrevMomH   = Builder.RegisterExternalTexture("RTSVGF_PrevMom",   HistoryMoments[PrevIdx], ERHIAccess::SRVCompute);
        PrevNDH    = Builder.RegisterExternalTexture("RTSVGF_PrevND",    HistoryNormalDepth[PrevIdx], ERHIAccess::SRVCompute);
    }

    const uint32 GroupsX = (W + 7u) / 8u;
    const uint32 GroupsY = (H + 7u) / 8u;

    TArray<FRDGTextureUsage> TempReads = {
        { InputHDR,               ERHIAccess::SRVCompute },
        { RawHDR,                 ERHIAccess::SRVCompute },
        { Guides.AlbedoRoughness, ERHIAccess::SRVCompute },
        { Guides.NormalDepth,     ERHIAccess::SRVCompute },
        { Guides.Emissive,        ERHIAccess::SRVCompute },
        { Guides.MotionVector,    ERHIAccess::SRVCompute }
    };
    if (bUsePrev)
    {
        TempReads.push_back({ PrevIllumH, ERHIAccess::SRVCompute });
        TempReads.push_back({ PrevMomH,   ERHIAccess::SRVCompute });
        TempReads.push_back({ PrevNDH,    ERHIAccess::SRVCompute });
    }

    Builder.AddPass("RayTracingSVGF_Temporal", TempReads,
        { { AccumAlbH,   ERHIAccess::UAVCompute },
          { AccumEmH,    ERHIAccess::UAVCompute },
          { CurrIllumH,  ERHIAccess::UAVCompute },
          { CurrMomH,    ERHIAccess::UAVCompute },
          { CurrNDH,     ERHIAccess::UAVCompute },
          { EffAlbedo,   ERHIAccess::UAVCompute },
          { EffEmissive, ERHIAccess::UAVCompute } },
        [this, ActiveUB, U, InputHDR, RawHDR, Guides,
         PrevIllumH, PrevMomH, PrevNDH,
         AccumAlbH, AccumEmH, CurrIllumH, CurrMomH, CurrNDH, EffAlbedo, EffEmissive,
         bUsePrev, GroupsX, GroupsY](FRDGPassExecuteContext& Ctx)
    {
        auto& Cmd = Ctx.RHICmdList;
        Cmd.UpdateBuffer(ActiveUB, &U, sizeof(U));
        Cmd.SetComputePipeline(TemporalPSO);
        const uint32 Fallback = Ctx.GetTexture(InputHDR)->GetBindlessIndex();
        FRTDenoiserTemporalPC PC{};
        PC.ViewBufIdx          = ActiveUB->GetBindlessIndex();
        PC.InputHDRIdx         = Fallback;
        PC.RawHDRIdx           = Ctx.GetTexture(RawHDR)->GetBindlessIndex();
        PC.GuideAlbedoIdx      = Ctx.GetTexture(Guides.AlbedoRoughness)->GetBindlessIndex();
        PC.GuideNormalDepthIdx = Ctx.GetTexture(Guides.NormalDepth)->GetBindlessIndex();
        PC.GuideEmissiveIdx    = Ctx.GetTexture(Guides.Emissive)->GetBindlessIndex();
        PC.MotionVecIdx        = Ctx.GetTexture(Guides.MotionVector)->GetBindlessIndex();
        PC.PrevIllumIdx        = bUsePrev ? Ctx.GetTexture(PrevIllumH)->GetBindlessIndex() : Fallback;
        PC.PrevMomentsIdx      = bUsePrev ? Ctx.GetTexture(PrevMomH)->GetBindlessIndex()   : Fallback;
        PC.PrevNormalDepthIdx  = bUsePrev ? Ctx.GetTexture(PrevNDH)->GetBindlessIndex()    : Fallback;
        PC.AccumAlbedoUavIdx   = Ctx.GetTexture(AccumAlbH)->GetBindlessUAVIndex();
        PC.AccumEmissiveUavIdx = Ctx.GetTexture(AccumEmH)->GetBindlessUAVIndex();
        PC.OutIllumUavIdx      = Ctx.GetTexture(CurrIllumH)->GetBindlessUAVIndex();
        PC.OutMomentsUavIdx    = Ctx.GetTexture(CurrMomH)->GetBindlessUAVIndex();
        PC.OutNormalDepthUavIdx= Ctx.GetTexture(CurrNDH)->GetBindlessUAVIndex();
        PC.OutEffAlbedoUavIdx  = Ctx.GetTexture(EffAlbedo)->GetBindlessUAVIndex();
        PC.OutEffEmissiveUavIdx= Ctx.GetTexture(EffEmissive)->GetBindlessUAVIndex();
        Cmd.SetPushConstants(&PC, sizeof(PC));
        Cmd.Dispatch(GroupsX, GroupsY, 1u);
    });

    auto AddAtrous = [&](const char* PassName, FRDGTextureHandle Src, FRDGTextureHandle Dst, uint32 StepSize, bool bFinal)
    {
        Builder.AddPass(PassName,
            { { Src,                    ERHIAccess::SRVCompute },
              { CurrMomH,               ERHIAccess::SRVCompute },
              { CurrNDH,                ERHIAccess::SRVCompute },
              { Guides.AlbedoRoughness, ERHIAccess::SRVCompute },
              { EffAlbedo,              ERHIAccess::SRVCompute },
              { EffEmissive,            ERHIAccess::SRVCompute },
              { InputHDR,               ERHIAccess::SRVCompute } },
            { { Dst, ERHIAccess::UAVCompute } },
            [this, ActiveUB, Src, CurrMomH, CurrNDH, Guides, EffAlbedo, EffEmissive, InputHDR, Dst,
             StepSize, bFinal, GroupsX, GroupsY](FRDGPassExecuteContext& Ctx)
        {
            auto& Cmd = Ctx.RHICmdList;
            Cmd.SetComputePipeline(AtrousPSO);
            FRTDenoiserAtrousPC PC{};
            PC.ViewBufIdx          = ActiveUB->GetBindlessIndex();
            PC.SrcIllumIdx         = Ctx.GetTexture(Src)->GetBindlessIndex();
            PC.MomentsIdx          = Ctx.GetTexture(CurrMomH)->GetBindlessIndex();
            PC.NormalDepthIdx      = Ctx.GetTexture(CurrNDH)->GetBindlessIndex();
            PC.GuideAlbedoRoughIdx = Ctx.GetTexture(Guides.AlbedoRoughness)->GetBindlessIndex();
            PC.EffAlbedoIdx        = Ctx.GetTexture(EffAlbedo)->GetBindlessIndex();
            PC.EffEmissiveIdx      = Ctx.GetTexture(EffEmissive)->GetBindlessIndex();
            PC.InputHDRIdx         = Ctx.GetTexture(InputHDR)->GetBindlessIndex();
            PC.OutUavIdx           = Ctx.GetTexture(Dst)->GetBindlessUAVIndex();
            PC.StepSize            = StepSize;
            PC.bIsFinalPass        = bFinal ? 1u : 0u;
            Cmd.SetPushConstants(&PC, sizeof(PC));
            Cmd.Dispatch(GroupsX, GroupsY, 1u);
        });
    };

    const uint32 Iters = std::clamp(AtrousIterations, 0u, 5u);
    if (Iters == 0u)
    {
        AddAtrous("RayTracingSVGF_Atrous_0", CurrIllumH, OutHDR, 0u, true);
    }
    else
    {
        static const char* PassNames[5] = {
            "RayTracingSVGF_Atrous_0",
            "RayTracingSVGF_Atrous_1",
            "RayTracingSVGF_Atrous_2",
            "RayTracingSVGF_Atrous_3",
            "RayTracingSVGF_Atrous_4"
        };
        FRDGTextureHandle Tmp1 = (Iters >= 2u) ? Builder.CreateTexture("RTSVGF_Tmp1", HalfFDesc) : FRDGTextureHandle{};
        FRDGTextureHandle Tmp2 = (Iters >= 3u) ? Builder.CreateTexture("RTSVGF_Tmp2", HalfFDesc) : FRDGTextureHandle{};

        FRDGTextureHandle Src = CurrIllumH;
        for (uint32 i = 0; i < Iters; ++i)
        {
            const bool bFinal = (i + 1u == Iters);
            FRDGTextureHandle Dst = bFinal ? OutHDR : ((i % 2u == 0u) ? Tmp1 : Tmp2);
            AddAtrous(PassNames[i], Src, Dst, 1u << i, bFinal);
            Src = Dst;
        }
    }

    HistoryReadIdx = CurrIdx;
    bHasHistory = true;
    bAccumGuidesValid = true;
    bPrevDemodulateAlbedo = bDemodulateAlbedo;
    LastExecutedFrameIndex = FrameIndex;
    LastAccumFrameCount = EffectiveAccumN;
    return OutHDR;
}
