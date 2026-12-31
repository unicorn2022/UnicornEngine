#include "RayTracingDenoiserPass.h"
#include "DynamicRHI.h"
#include "ShaderCompiler.h"
#include "SharedGpuTypes.h"
#include <algorithm>

namespace
{
    struct FReBLURPrePassPC
    {
        uint32 ViewBufIdx;
        uint32 RawHDRIdx;
        uint32 GuideAlbedoIdx;
        uint32 GuideNormalDepthIdx;
        uint32 GuideEmissiveIdx;
        uint32 OutPrePassUavIdx;
        uint32 Pad0;
        uint32 Pad1;
    };

    struct FReBLURTemporalPC
    {
        uint32 ViewBufIdx;
        uint32 InputHDRIdx;
        uint32 PrePassIdx;
        uint32 GuideAlbedoIdx;
        uint32 GuideNormalDepthIdx;
        uint32 GuideEmissiveIdx;
        uint32 MotionVecIdx;
        uint32 PrevSlowIdx;
        uint32 PrevFastIdx;
        uint32 PrevHistLenIdx;
        uint32 PrevNormalDepthIdx;
        uint32 AccumAlbedoUavIdx;
        uint32 AccumEmissiveUavIdx;
        uint32 OutSlowUavIdx;
        uint32 OutFastUavIdx;
        uint32 OutHistLenUavIdx;
        uint32 OutNormalDepthUavIdx;
        uint32 OutEffAlbedoUavIdx;
        uint32 OutEffEmissiveUavIdx;
        uint32 Pad0;
    };

    struct FReBLURHistoryFixPC
    {
        uint32 ViewBufIdx;
        uint32 SrcSlowIdx;
        uint32 HistLenIdx;
        uint32 NormalDepthIdx;
        uint32 OutSlowUavIdx;
        uint32 Pad0;
        uint32 Pad1;
        uint32 Pad2;
    };

    struct FReBLURBlurPC
    {
        uint32 ViewBufIdx;
        uint32 SrcIdx;
        uint32 HistLenIdx;
        uint32 NormalDepthIdx;
        uint32 GuideAlbedoIdx;
        uint32 EffAlbedoIdx;
        uint32 EffEmissiveIdx;
        uint32 InputHDRIdx;
        uint32 OutUavIdx;
        uint32 bIsFinalPass;
        float  RadiusScale;
        uint32 Pad0;
    };
}

FRayTracingReBLURDenoiserPass::FRayTracingReBLURDenoiserPass()
{
    Desc.TypeName = "RayTracingReBLURDenoiserPass";
    Desc.StageId = "RayTracingDenoiser";
    Desc.DisplayName = LOCTEXT("Pass_RT_ReBLUR", "光追降噪: ReBLUR (NRD 算法原生 HLSL 实现 · 含 PSR)");
    Desc.Category = LOCTEXT("Cat_PathTracing", "纯光追管线");
    Desc.BriefDescription = LOCTEXT("Pass_RT_ReBLUR_Brief",
        "参考 NVIDIA NRD ReBLUR 算法的原生 HLSL 四阶段降噪器（YCoCg + 归一化击中距离 PrePass、Fast/Slow 双路时域累积与 Anti-Lag、新生像素多步距 HistoryFix、击中距离与粗糙度自适应旋转泊松模糊），原生支持 PSR 虚拟表面引导与静态累积无偏收敛。");
    Desc.Inputs = {
        { "InputHDR",       LOCTEXT("Pin_RTDN_In",  "输入 HDR"),          LOCTEXT("Pin_RTDN_In_D",  "来自累积或光追核心的线性 HDR"), EPassPinDirection::Input, EPassResourceKind::Texture2D, EPixelFormat::R16G16B16A16_SFLOAT },
        { "PathTracingHDR", LOCTEXT("Pin_RTDN_Raw", "单帧光追 HDR"),      LOCTEXT("Pin_RTDN_Raw_D", "单帧原始样本 HDR"),               EPassPinDirection::Input, EPassResourceKind::Texture2D, EPixelFormat::R16G16B16A16_SFLOAT },
        { "PTGuideAlbedo",  LOCTEXT("Pin_RTDN_Alb", "反照率/粗糙度 AOV"), LOCTEXT("Pin_RTDN_Alb_D", "主表面/PSR 展开解调反照率"),     EPassPinDirection::Input, EPassResourceKind::Texture2D, EPixelFormat::R16G16B16A16_SFLOAT }
    };
    Desc.Outputs = {
        { "DenoisedHDR",    LOCTEXT("Pin_RTDN_Out", "降噪 HDR 输出"),     LOCTEXT("Pin_RTDN_Out_D", "全分辨率降噪后的线性 HDR 图像"),  EPassPinDirection::Output, EPassResourceKind::Texture2D, EPixelFormat::R16G16B16A16_SFLOAT }
    };
    Desc.PrivateResources = {
        { "ReBLUR_SlowHist[2]", LOCTEXT("Res_RBL_Slow", "乒乓慢速历史 (YCoCg+HitD)"), EPassResourceKind::Texture2D, "全分辨率 RGBA16F ×2", 0, 16 * 1024 * 1024, true },
        { "ReBLUR_FastHist[2]", LOCTEXT("Res_RBL_Fast", "乒乓快速历史 (Anti-Lag)"),   EPassResourceKind::Texture2D, "全分辨率 RGBA16F ×2", 0, 16 * 1024 * 1024, true },
        { "ReBLUR_HistLen[2]",  LOCTEXT("Res_RBL_Len",  "乒乓历史帧长"),              EPassResourceKind::Texture2D, "全分辨率 RGBA16F ×2", 0, 16 * 1024 * 1024, true },
        { "ReBLUR_NDHist[2]",   LOCTEXT("Res_RBL_ND",   "乒乓法线深度 (含 PSR)"),     EPassResourceKind::Texture2D, "全分辨率 RGBA32F ×2", 0, 32 * 1024 * 1024, true }
    };
}

FPassMemoryFootprint FRayTracingReBLURDenoiserPass::GetMemoryFootprint(const FIntPoint& ViewportSize) const
{
    const uint64 Pixels = static_cast<uint64>(std::max(1, ViewportSize.X)) * static_cast<uint64>(std::max(1, ViewportSize.Y));
    FPassMemoryFootprint FP;
    FP.GpuPersistentBytes = Pixels * (8ull * 6ull + 16ull * 2ull + 16ull * 2ull)
                          + GMaxFramesInFlight * sizeof(FReBLURUniformGPU);
    FP.GpuTransientEstBytes = Pixels * 8ull * 6ull;
    return FP;
}

bool FRayTracingReBLURDenoiserPass::Initialize(FDynamicRHI& RHI)
{
    auto& SCM = FShaderCompilerManager::Get();
    auto LoadCS = [&](const char* Path, const char* DebugName) -> FRHIComputePipelineStateRef
    {
        auto Out = SCM.CompileShader({ Path, "MainCS", EShaderFrequency::Compute });
        if (!Out.bSuccess) return nullptr;
        auto Shader = RHI.CreateShader(EShaderFrequency::Compute, Out.SpirvBytes, "MainCS", DebugName);
        return Shader ? RHI.CreateComputePipelineState(Shader, DebugName) : nullptr;
    };

    PrePassPSO    = LoadCS("/Features/PathTracing/RayTracingReBLURPrePass.usf",    "ReBLUR_PrePassPSO");
    TemporalPSO   = LoadCS("/Features/PathTracing/RayTracingReBLURTemporal.usf",   "ReBLUR_TemporalPSO");
    HistoryFixPSO = LoadCS("/Features/PathTracing/RayTracingReBLURHistoryFix.usf", "ReBLUR_HistoryFixPSO");
    BlurPSO       = LoadCS("/Features/PathTracing/RayTracingReBLURBlur.usf",       "ReBLUR_BlurPSO");

    for (uint32 i = 0; i < GMaxFramesInFlight; ++i)
    {
        FRHIBufferDesc UDesc;
        UDesc.SizeBytes = sizeof(FReBLURUniformGPU);
        UDesc.Stride    = sizeof(FReBLURUniformGPU);
        UDesc.Usage     = EBufferUsageFlags::StorageBuffer | EBufferUsageFlags::CpuVisible;
        UDesc.DebugName = "ReBLUR_Uniform_" + std::to_string(i);
        UniformBuffers[i] = RHI.CreateBuffer(UDesc, nullptr);
    }

    return PrePassPSO && TemporalPSO && HistoryFixPSO && BlurPSO && UniformBuffers[0];
}

void FRayTracingReBLURDenoiserPass::ResetHistoryResources()
{
    for (uint32 i = 0; i < 2; ++i)
    {
        HistorySlow[i].reset();
        HistoryFast[i].reset();
        HistoryLen[i].reset();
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

void FRayTracingReBLURDenoiserPass::Shutdown()
{
    ResetHistoryResources();
    for (uint32 i = 0; i < GMaxFramesInFlight; ++i)
    {
        UniformBuffers[i].reset();
    }
    BlurPSO.reset();
    HistoryFixPSO.reset();
    TemporalPSO.reset();
    PrePassPSO.reset();
}

bool FRayTracingReBLURDenoiserPass::EnsureHistoryResources(FDynamicRHI& RHI, uint32 W, uint32 H)
{
    if (CachedSize.X == static_cast<int32>(W) && CachedSize.Y == static_cast<int32>(H) &&
        HistorySlow[0] && HistorySlow[1] &&
        HistoryFast[0] && HistoryFast[1] &&
        HistoryLen[0] && HistoryLen[1] &&
        HistoryNormalDepth[0] && HistoryNormalDepth[1] &&
        AccumGuideAlbedo && AccumGuideEmissive)
    {
        return true;
    }

    ResetHistoryResources();
    const ETextureUsageFlags Flags = ETextureUsageFlags::Sampled | ETextureUsageFlags::Storage;
    for (uint32 i = 0; i < 2; ++i)
    {
        HistorySlow[i] = RHI.CreateTexture2D(
            { W, H, 1, 1, EPixelFormat::R16G16B16A16_SFLOAT, Flags, "ReBLUR_SlowHist_" + std::to_string(i) }, nullptr, 0);
        HistoryFast[i] = RHI.CreateTexture2D(
            { W, H, 1, 1, EPixelFormat::R16G16B16A16_SFLOAT, Flags, "ReBLUR_FastHist_" + std::to_string(i) }, nullptr, 0);
        HistoryLen[i] = RHI.CreateTexture2D(
            { W, H, 1, 1, EPixelFormat::R16G16B16A16_SFLOAT, Flags, "ReBLUR_HistLen_" + std::to_string(i) }, nullptr, 0);
        HistoryNormalDepth[i] = RHI.CreateTexture2D(
            { W, H, 1, 1, EPixelFormat::R32G32B32A32_SFLOAT, Flags, "ReBLUR_NDHist_" + std::to_string(i) }, nullptr, 0);
        bHistoryInitialized[i] = false;
    }

    AccumGuideAlbedo = RHI.CreateTexture2D(
        { W, H, 1, 1, EPixelFormat::R32G32B32A32_SFLOAT, Flags, "ReBLUR_AccumAlbedo" }, nullptr, 0);
    AccumGuideEmissive = RHI.CreateTexture2D(
        { W, H, 1, 1, EPixelFormat::R32G32B32A32_SFLOAT, Flags, "ReBLUR_AccumEmissive" }, nullptr, 0);
    bAccumGuidesInitialized = false;

    CachedSize = { static_cast<int32>(W), static_cast<int32>(H) };
    HistoryReadIdx = 0;
    bHasHistory = false;
    return HistorySlow[0] && HistoryFast[0] && HistoryLen[0] && HistoryNormalDepth[0] && AccumGuideAlbedo && AccumGuideEmissive;
}

FRDGTextureHandle FRayTracingReBLURDenoiserPass::AddToRDG(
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
        !GDynamicRHI || !PrePassPSO || !TemporalPSO || !HistoryFixPSO || !BlurPSO)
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

    const uint32 EffectiveAccumN = AccumState.bActive ? (AccumState.FrameCount + 1u) : 0u;
    const bool bStaticAccumMode = (EffectiveAccumN >= 2u);
    const bool bContinuousFrame = (LastExecutedFrameIndex != ~0ull) && (FrameIndex == LastExecutedFrameIndex + 1ull);
    const bool bAccumReset = bStaticAccumMode && (EffectiveAccumN < LastAccumFrameCount);
    const bool bUsePrev = bHasHistory && bHistoryInitialized[PrevIdx] && bContinuousFrame && !bAccumReset;
    const bool bUseAccumGuides = bAccumGuidesValid && bAccumGuidesInitialized && bContinuousFrame && !bAccumReset && (bPrevDemodulateAlbedo == bDemodulateAlbedo);

    FReBLURUniformGPU U{};
    U.ViewportW            = W;
    U.ViewportH            = H;
    U.AccumFrameCount      = bStaticAccumMode ? EffectiveAccumN : 0u;
    U.FrameIndex           = static_cast<uint32>(FrameIndex);
    U.Flags                = (bUsePrev ? 1u : 0u)
                           | (bEnableTemporal ? 2u : 0u)
                           | (bDemodulateAlbedo ? 4u : 0u)
                           | ((bStaticAccumMode && AccumState.bFrozen) ? 8u : 0u)
                           | (bEnablePrePass ? 16u : 0u)
                           | (bEnableHistoryFix ? 32u : 0u)
                           | (bUseAccumGuides ? 64u : 0u);
    U.MaxAccumFrames       = std::clamp(MaxAccumFrames, 2u, 63u);
    U.MaxFastAccumFrames   = std::clamp(MaxFastAccumFrames, 1u, U.MaxAccumFrames);
    U.HistoryFixFrames     = std::clamp(HistoryFixFrames, 0u, 8u);
    U.MaxBlurRadius        = std::clamp(MaxBlurRadius, 1.0f, 36.0f);
    U.AntiLagStrength      = std::clamp(AntiLagStrength, 0.0f, 1.0f);
    U.PlaneDistSensitivity = std::clamp(PlaneDistSensitivity, 0.005f, 0.25f);
    U.NormalPower          = std::clamp(NormalPower, 4.0f, 128.0f);
    U.HitDistScale         = std::clamp(HitDistScale, 0.2f, 20.0f);
    U.RoughnessSensitivity = std::clamp(RoughnessSensitivity, 0.02f, 1.0f);
    U.NearZ                = View.NearZ;

    const FRHITextureDesc HalfFDesc{ W, H, 1, 1, EPixelFormat::R16G16B16A16_SFLOAT,
        ETextureUsageFlags::Sampled | ETextureUsageFlags::Storage };
    FRDGTextureHandle PrePassTex  = Builder.CreateTexture("ReBLUR_PrePass",     HalfFDesc);
    FRDGTextureHandle FixSlowTex  = Builder.CreateTexture("ReBLUR_FixSlow",     HalfFDesc);
    FRDGTextureHandle BlurTmpTex  = Builder.CreateTexture("ReBLUR_MainBlur",    HalfFDesc);
    FRDGTextureHandle EffAlbedo   = Builder.CreateTexture("ReBLUR_EffAlbedo",   HalfFDesc);
    FRDGTextureHandle EffEmissive = Builder.CreateTexture("ReBLUR_EffEmissive", HalfFDesc);
    FRDGTextureHandle OutHDR      = Builder.CreateTexture("DenoisedHDR",        HalfFDesc);

    FRDGTextureHandle CurrSlowH = Builder.RegisterExternalTexture(
        "ReBLUR_CurrSlow", HistorySlow[CurrIdx], bHistoryInitialized[CurrIdx] ? ERHIAccess::SRVCompute : ERHIAccess::Unknown);
    FRDGTextureHandle CurrFastH = Builder.RegisterExternalTexture(
        "ReBLUR_CurrFast", HistoryFast[CurrIdx], bHistoryInitialized[CurrIdx] ? ERHIAccess::SRVCompute : ERHIAccess::Unknown);
    FRDGTextureHandle CurrLenH  = Builder.RegisterExternalTexture(
        "ReBLUR_CurrLen",  HistoryLen[CurrIdx], bHistoryInitialized[CurrIdx] ? ERHIAccess::SRVCompute : ERHIAccess::Unknown);
    FRDGTextureHandle CurrNDH   = Builder.RegisterExternalTexture(
        "ReBLUR_CurrND",   HistoryNormalDepth[CurrIdx], bHistoryInitialized[CurrIdx] ? ERHIAccess::SRVCompute : ERHIAccess::Unknown);
    Builder.QueueTextureExtraction(CurrSlowH, ERHIAccess::SRVCompute);
    Builder.QueueTextureExtraction(CurrFastH, ERHIAccess::SRVCompute);
    Builder.QueueTextureExtraction(CurrLenH,  ERHIAccess::SRVCompute);
    Builder.QueueTextureExtraction(CurrNDH,   ERHIAccess::SRVCompute);
    bHistoryInitialized[CurrIdx] = true;

    FRDGTextureHandle AccumAlbH = Builder.RegisterExternalTexture(
        "ReBLUR_AccumAlb", AccumGuideAlbedo, bAccumGuidesInitialized ? ERHIAccess::UAVCompute : ERHIAccess::Unknown);
    FRDGTextureHandle AccumEmH  = Builder.RegisterExternalTexture(
        "ReBLUR_AccumEm",  AccumGuideEmissive, bAccumGuidesInitialized ? ERHIAccess::UAVCompute : ERHIAccess::Unknown);
    Builder.QueueTextureExtraction(AccumAlbH, ERHIAccess::UAVCompute);
    Builder.QueueTextureExtraction(AccumEmH,  ERHIAccess::UAVCompute);
    bAccumGuidesInitialized = true;

    FRDGTextureHandle PrevSlowH, PrevFastH, PrevLenH, PrevNDH;
    if (bUsePrev)
    {
        PrevSlowH = Builder.RegisterExternalTexture("ReBLUR_PrevSlow", HistorySlow[PrevIdx], ERHIAccess::SRVCompute);
        PrevFastH = Builder.RegisterExternalTexture("ReBLUR_PrevFast", HistoryFast[PrevIdx], ERHIAccess::SRVCompute);
        PrevLenH  = Builder.RegisterExternalTexture("ReBLUR_PrevLen",  HistoryLen[PrevIdx], ERHIAccess::SRVCompute);
        PrevNDH   = Builder.RegisterExternalTexture("ReBLUR_PrevND",   HistoryNormalDepth[PrevIdx], ERHIAccess::SRVCompute);
    }

    const uint32 GroupsX = (W + 7u) / 8u;
    const uint32 GroupsY = (H + 7u) / 8u;

    // 1. PrePass (YCoCg + Normalized HitDistance packing & rotated Poisson pre-filter)
    Builder.AddPass("ReBLUR_PrePass",
        { { RawHDR, ERHIAccess::SRVCompute },
          { Guides.AlbedoRoughness, ERHIAccess::SRVCompute },
          { Guides.NormalDepth, ERHIAccess::SRVCompute },
          { Guides.Emissive, ERHIAccess::SRVCompute } },
        { { PrePassTex, ERHIAccess::UAVCompute } },
        [this, ActiveUB, U, RawHDR, Guides, PrePassTex, GroupsX, GroupsY](FRDGPassExecuteContext& Ctx)
    {
        auto& Cmd = Ctx.RHICmdList;
        Cmd.UpdateBuffer(ActiveUB, &U, sizeof(U));
        Cmd.SetComputePipeline(PrePassPSO);
        FReBLURPrePassPC PC{};
        PC.ViewBufIdx          = ActiveUB->GetBindlessIndex();
        PC.RawHDRIdx           = Ctx.GetTexture(RawHDR)->GetBindlessIndex();
        PC.GuideAlbedoIdx      = Ctx.GetTexture(Guides.AlbedoRoughness)->GetBindlessIndex();
        PC.GuideNormalDepthIdx = Ctx.GetTexture(Guides.NormalDepth)->GetBindlessIndex();
        PC.GuideEmissiveIdx    = Ctx.GetTexture(Guides.Emissive)->GetBindlessIndex();
        PC.OutPrePassUavIdx    = Ctx.GetTexture(PrePassTex)->GetBindlessUAVIndex();
        Cmd.SetPushConstants(&PC, sizeof(PC));
        Cmd.Dispatch(GroupsX, GroupsY, 1u);
    });

    // 2. Dual-speed Fast/Slow Temporal Accumulation with Anti-Lag
    TArray<FRDGTextureUsage> TempReads = {
        { InputHDR,               ERHIAccess::SRVCompute },
        { PrePassTex,             ERHIAccess::SRVCompute },
        { Guides.AlbedoRoughness, ERHIAccess::SRVCompute },
        { Guides.NormalDepth,     ERHIAccess::SRVCompute },
        { Guides.Emissive,        ERHIAccess::SRVCompute },
        { Guides.MotionVector,    ERHIAccess::SRVCompute }
    };
    if (bUsePrev)
    {
        TempReads.push_back({ PrevSlowH, ERHIAccess::SRVCompute });
        TempReads.push_back({ PrevFastH, ERHIAccess::SRVCompute });
        TempReads.push_back({ PrevLenH,  ERHIAccess::SRVCompute });
        TempReads.push_back({ PrevNDH,   ERHIAccess::SRVCompute });
    }
    Builder.AddPass("ReBLUR_Temporal", TempReads,
        { { AccumAlbH,   ERHIAccess::UAVCompute },
          { AccumEmH,    ERHIAccess::UAVCompute },
          { CurrSlowH,   ERHIAccess::UAVCompute },
          { CurrFastH,   ERHIAccess::UAVCompute },
          { CurrLenH,    ERHIAccess::UAVCompute },
          { CurrNDH,     ERHIAccess::UAVCompute },
          { EffAlbedo,   ERHIAccess::UAVCompute },
          { EffEmissive, ERHIAccess::UAVCompute } },
        [this, ActiveUB, InputHDR, PrePassTex, Guides,
         PrevSlowH, PrevFastH, PrevLenH, PrevNDH,
         AccumAlbH, AccumEmH, CurrSlowH, CurrFastH, CurrLenH, CurrNDH, EffAlbedo, EffEmissive,
         bUsePrev, GroupsX, GroupsY](FRDGPassExecuteContext& Ctx)
    {
        auto& Cmd = Ctx.RHICmdList;
        Cmd.SetComputePipeline(TemporalPSO);
        const uint32 Fallback = Ctx.GetTexture(PrePassTex)->GetBindlessIndex();
        FReBLURTemporalPC PC{};
        PC.ViewBufIdx          = ActiveUB->GetBindlessIndex();
        PC.InputHDRIdx         = Ctx.GetTexture(InputHDR)->GetBindlessIndex();
        PC.PrePassIdx          = Fallback;
        PC.GuideAlbedoIdx      = Ctx.GetTexture(Guides.AlbedoRoughness)->GetBindlessIndex();
        PC.GuideNormalDepthIdx = Ctx.GetTexture(Guides.NormalDepth)->GetBindlessIndex();
        PC.GuideEmissiveIdx    = Ctx.GetTexture(Guides.Emissive)->GetBindlessIndex();
        PC.MotionVecIdx        = Ctx.GetTexture(Guides.MotionVector)->GetBindlessIndex();
        PC.PrevSlowIdx         = bUsePrev ? Ctx.GetTexture(PrevSlowH)->GetBindlessIndex() : Fallback;
        PC.PrevFastIdx         = bUsePrev ? Ctx.GetTexture(PrevFastH)->GetBindlessIndex() : Fallback;
        PC.PrevHistLenIdx      = bUsePrev ? Ctx.GetTexture(PrevLenH)->GetBindlessIndex() : Fallback;
        PC.PrevNormalDepthIdx  = bUsePrev ? Ctx.GetTexture(PrevNDH)->GetBindlessIndex() : Ctx.GetTexture(Guides.NormalDepth)->GetBindlessIndex();
        PC.AccumAlbedoUavIdx   = Ctx.GetTexture(AccumAlbH)->GetBindlessUAVIndex();
        PC.AccumEmissiveUavIdx = Ctx.GetTexture(AccumEmH)->GetBindlessUAVIndex();
        PC.OutSlowUavIdx       = Ctx.GetTexture(CurrSlowH)->GetBindlessUAVIndex();
        PC.OutFastUavIdx       = Ctx.GetTexture(CurrFastH)->GetBindlessUAVIndex();
        PC.OutHistLenUavIdx    = Ctx.GetTexture(CurrLenH)->GetBindlessUAVIndex();
        PC.OutNormalDepthUavIdx= Ctx.GetTexture(CurrNDH)->GetBindlessUAVIndex();
        PC.OutEffAlbedoUavIdx  = Ctx.GetTexture(EffAlbedo)->GetBindlessUAVIndex();
        PC.OutEffEmissiveUavIdx= Ctx.GetTexture(EffEmissive)->GetBindlessUAVIndex();
        Cmd.SetPushConstants(&PC, sizeof(PC));
        Cmd.Dispatch(GroupsX, GroupsY, 1u);
    });

    // 3. Multi-stride HistoryFix for newly disoccluded pixels
    Builder.AddPass("ReBLUR_HistoryFix",
        { { CurrSlowH, ERHIAccess::SRVCompute },
          { CurrLenH,  ERHIAccess::SRVCompute },
          { CurrNDH,   ERHIAccess::SRVCompute } },
        { { FixSlowTex, ERHIAccess::UAVCompute } },
        [this, ActiveUB, CurrSlowH, CurrLenH, CurrNDH, FixSlowTex, GroupsX, GroupsY](FRDGPassExecuteContext& Ctx)
    {
        auto& Cmd = Ctx.RHICmdList;
        Cmd.SetComputePipeline(HistoryFixPSO);
        FReBLURHistoryFixPC PC{};
        PC.ViewBufIdx     = ActiveUB->GetBindlessIndex();
        PC.SrcSlowIdx     = Ctx.GetTexture(CurrSlowH)->GetBindlessIndex();
        PC.HistLenIdx     = Ctx.GetTexture(CurrLenH)->GetBindlessIndex();
        PC.NormalDepthIdx = Ctx.GetTexture(CurrNDH)->GetBindlessIndex();
        PC.OutSlowUavIdx  = Ctx.GetTexture(FixSlowTex)->GetBindlessUAVIndex();
        Cmd.SetPushConstants(&PC, sizeof(PC));
        Cmd.Dispatch(GroupsX, GroupsY, 1u);
    });

    // 4a. Main Blur + 4b. Post Blur (with YCoCg -> Linear RGB & PSR remodulation)
    auto AddBlur = [&](const char* Name, FRDGTextureHandle Src, FRDGTextureHandle Dst, float RadScale, bool bFinal)
    {
        Builder.AddPass(Name,
            { { Src, ERHIAccess::SRVCompute },
              { CurrLenH, ERHIAccess::SRVCompute },
              { CurrNDH, ERHIAccess::SRVCompute },
              { Guides.AlbedoRoughness, ERHIAccess::SRVCompute },
              { EffAlbedo, ERHIAccess::SRVCompute },
              { EffEmissive, ERHIAccess::SRVCompute },
              { InputHDR, ERHIAccess::SRVCompute } },
            { { Dst, ERHIAccess::UAVCompute } },
            [this, ActiveUB, Src, CurrLenH, CurrNDH, Guides, EffAlbedo, EffEmissive, InputHDR, Dst, RadScale, bFinal, GroupsX, GroupsY](FRDGPassExecuteContext& Ctx)
        {
            auto& Cmd = Ctx.RHICmdList;
            Cmd.SetComputePipeline(BlurPSO);
            FReBLURBlurPC PC{};
            PC.ViewBufIdx     = ActiveUB->GetBindlessIndex();
            PC.SrcIdx         = Ctx.GetTexture(Src)->GetBindlessIndex();
            PC.HistLenIdx     = Ctx.GetTexture(CurrLenH)->GetBindlessIndex();
            PC.NormalDepthIdx = Ctx.GetTexture(CurrNDH)->GetBindlessIndex();
            PC.GuideAlbedoIdx = Ctx.GetTexture(Guides.AlbedoRoughness)->GetBindlessIndex();
            PC.EffAlbedoIdx   = Ctx.GetTexture(EffAlbedo)->GetBindlessIndex();
            PC.EffEmissiveIdx = Ctx.GetTexture(EffEmissive)->GetBindlessIndex();
            PC.InputHDRIdx    = Ctx.GetTexture(InputHDR)->GetBindlessIndex();
            PC.OutUavIdx      = Ctx.GetTexture(Dst)->GetBindlessUAVIndex();
            PC.bIsFinalPass   = bFinal ? 1u : 0u;
            PC.RadiusScale    = RadScale;
            Cmd.SetPushConstants(&PC, sizeof(PC));
            Cmd.Dispatch(GroupsX, GroupsY, 1u);
        });
    };

    AddBlur("ReBLUR_MainBlur", FixSlowTex, BlurTmpTex, 1.0f, false);
    AddBlur("ReBLUR_PostBlur", BlurTmpTex, OutHDR,     0.45f, true);

    HistoryReadIdx = CurrIdx;
    bHasHistory = true;
    bAccumGuidesValid = true;
    bPrevDemodulateAlbedo = bDemodulateAlbedo;
    LastExecutedFrameIndex = FrameIndex;
    LastAccumFrameCount = EffectiveAccumN;
    return OutHDR;
}
