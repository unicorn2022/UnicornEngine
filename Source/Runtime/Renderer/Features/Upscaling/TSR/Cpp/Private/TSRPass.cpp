#include "TSRPass.h"
#include "DynamicRHI.h"
#include "ShaderCompiler.h"
#include "UE59ExtendedGpuTypes.h"

namespace
{
    struct FTSRPushConstants
    {
        uint32 UniformBufIdx;
        uint32 InputHDRTexIdx;
        uint32 SceneDepthTexIdx;
        uint32 MotionVecTexIdx;
        uint32 ReactiveMaskTexIdx;
        uint32 DilatedVelUavIdx;
        uint32 LinearAlphaGuideTexIdx;
        uint32 PrevColorHistTexIdx;
        uint32 PrevAlphaHistTexIdx;
        uint32 CurrColorHistUavIdx;
        uint32 CurrAlphaHistUavIdx;
        uint32 LinearSamplerIdx;
    };
    static_assert(sizeof(FTSRPushConstants) == 48, "FTSRPushConstants must be 48 bytes");
}

FTSRPass::FTSRPass()
{
    Desc.TypeName = "TSRPass";
    Desc.StageId = "TemporalAA";
    Desc.DisplayName = LOCTEXT("Pass_TSR", "时域超分阶段: UE 5.9 TSR (紧凑线性 Alpha Guide 超分)");
    Desc.Category = LOCTEXT("Cat_Upscale", "抗锯齿与超分");
    Desc.BriefDescription = LOCTEXT("Pass_TSR_Brief",
        "UE 5.9 Temporal Super Resolution：R8_UNORM 预滤波分数线性 Alpha Guide（节省 37%+ 历史显存）、3x3 最近深度膨胀、Lanczos-2 与 5-Tap Catmull-Rom 重建。");
    Desc.Inputs = {
        { "SceneColorHDR", LOCTEXT("Pin_TSR_In",  "输入 HDR 场景颜色"), LOCTEXT("Pin_TSR_In_D",  ""), EPassPinDirection::Input, EPassResourceKind::Texture2D, EPixelFormat::R16G16B16A16_SFLOAT },
        { "SceneDepth",    LOCTEXT("Pin_TSR_Dep", "场景深度"),          LOCTEXT("Pin_TSR_Dep_D", ""), EPassPinDirection::Input, EPassResourceKind::Texture2D, EPixelFormat::D32_SFLOAT },
        { "MotionVector",  LOCTEXT("Pin_TSR_MV",  "运动矢量"),          LOCTEXT("Pin_TSR_MV_D",  ""), EPassPinDirection::Input, EPassResourceKind::Texture2D, EPixelFormat::R16G16_SFLOAT }
    };
    Desc.Outputs = {
        { "SceneColorTAA", LOCTEXT("Pin_TSR_Out", "TSR 超分输出 HDR"), LOCTEXT("Pin_TSR_Out_D", ""), EPassPinDirection::Output, EPassResourceKind::Texture2D, EPixelFormat::R16G16B16A16_SFLOAT }
    };
}

FPassMemoryFootprint FTSRPass::GetMemoryFootprint(const FIntPoint& ViewportSize) const
{
    const uint64 OutPixels = static_cast<uint64>(std::max(1, ViewportSize.X)) * static_cast<uint64>(std::max(1, ViewportSize.Y));
    FPassMemoryFootprint FP{};
    FP.GpuPersistentBytes   = OutPixels * (8ull + 1ull) * 2ull + GMaxFramesInFlight * sizeof(FTSRUniformGPU);
    FP.GpuTransientEstBytes = OutPixels * (8ull + 1ull);
    return FP;
}

void FTSRPass::ResetHistoryResources()
{
    bHistoryValid = false;
}

bool FTSRPass::Initialize(FDynamicRHI& RHI)
{
    LinearClampSampler = RHI.CreateSampler({ ESamplerFilter::Linear, ESamplerAddressMode::ClampToEdge, 1.0f });

    auto& SCM = FShaderCompilerManager::Get();
    SCM.InitializeDefaultMappings();
    const auto DilateOut  = SCM.CompileShader({ "/Features/Upscaling/TSR/TemporalSuperResolution.usf", "TSRDilateAndAlphaGuideCS",   EShaderFrequency::Compute });
    const auto UpscaleOut = SCM.CompileShader({ "/Features/Upscaling/TSR/TemporalSuperResolution.usf", "TSRHistoryUpdateUpscaleCS", EShaderFrequency::Compute });
    if (!DilateOut.bSuccess || !UpscaleOut.bSuccess)
    {
        return false;
    }

    DilateAndGuidePSO = RHI.CreateComputePipelineState(
        RHI.CreateShader(EShaderFrequency::Compute, DilateOut.SpirvBytes, "TSRDilateAndAlphaGuideCS", "TSR_DilateGuideCS"),
        "TSR_DilateGuidePSO");
    HistoryUpscalePSO = RHI.CreateComputePipelineState(
        RHI.CreateShader(EShaderFrequency::Compute, UpscaleOut.SpirvBytes, "TSRHistoryUpdateUpscaleCS", "TSR_HistoryUpscaleCS"),
        "TSR_HistoryUpscalePSO");

    for (uint32 i = 0; i < GMaxFramesInFlight; ++i)
    {
        UniformBuffers[i] = RHI.CreateBuffer({
            sizeof(FTSRUniformGPU), sizeof(FTSRUniformGPU),
            EBufferUsageFlags::StorageBuffer | EBufferUsageFlags::CpuVisible,
            FString("TSR_Uniform_") + std::to_string(i)
        });
    }

    ResetHistoryResources();
    return DilateAndGuidePSO && HistoryUpscalePSO && LinearClampSampler && UniformBuffers[0];
}

void FTSRPass::Shutdown()
{
    for (uint32 i = 0; i < 2u; ++i)
    {
        ColorHistoryTextures[i].reset();
        CompactLinearAlphaHistory[i].reset();
    }
    for (uint32 i = 0; i < GMaxFramesInFlight; ++i)
    {
        UniformBuffers[i].reset();
    }
    HistoryUpscalePSO.reset();
    DilateAndGuidePSO.reset();
    LinearClampSampler.reset();
    CachedOutW = 0;
    CachedOutH = 0;
    bHistoryValid = false;
    bSlotInitialized[0] = false;
    bSlotInitialized[1] = false;
}

void FTSRPass::EnsureHistory(FDynamicRHI& RHI, uint32 OutW, uint32 OutH)
{
    if (ColorHistoryTextures[0] && CompactLinearAlphaHistory[0] && CachedOutW == OutW && CachedOutH == OutH)
    {
        return;
    }
    for (uint32 i = 0; i < 2u; ++i)
    {
        ColorHistoryTextures[i] = RHI.CreateTexture2D({
            OutW, OutH, 1, 1,
            EPixelFormat::R16G16B16A16_SFLOAT,
            ETextureUsageFlags::Storage | ETextureUsageFlags::Sampled,
            FString("TSR_ColorHistory_") + std::to_string(i)
        }, nullptr, 0);
        CompactLinearAlphaHistory[i] = RHI.CreateTexture2D({
            OutW, OutH, 1, 1,
            EPixelFormat::R8_UNORM,
            ETextureUsageFlags::Storage | ETextureUsageFlags::Sampled,
            FString("TSR_CompactAlphaGuideHistory_") + std::to_string(i)
        }, nullptr, 0);
    }
    CachedOutW = OutW;
    CachedOutH = OutH;
    bHistoryValid = false;
    bSlotInitialized[0] = false;
    bSlotInitialized[1] = false;
}

FRDGTextureHandle FTSRPass::AddToRDG(
    FRDGBuilder& Builder,
    FRDGTextureHandle InputSceneHDR,
    FRDGTextureHandle SceneDepth,
    FRDGTextureHandle MotionVector,
    const FSceneView& View,
    const FIntPoint& OutputSize,
    FRDGTextureHandle ReactiveMask,
    uint64 FrameIndex)
{
    const FRHITextureDesc InDesc = Builder.GetTextureDesc(InputSceneHDR);
    const uint32 InW  = std::max(1u, InDesc.Width);
    const uint32 InH  = std::max(1u, InDesc.Height);
    const uint32 OutW = static_cast<uint32>(std::max(1, OutputSize.X));
    const uint32 OutH = static_cast<uint32>(std::max(1, OutputSize.Y));

    if (!GDynamicRHI || !DilateAndGuidePSO || !HistoryUpscalePSO)
    {
        return InputSceneHDR;
    }

    EnsureHistory(*GDynamicRHI, OutW, OutH);

    const uint32 Slot     = static_cast<uint32>(FrameIndex % GMaxFramesInFlight);
    const uint32 CurrHist = static_cast<uint32>(FrameIndex & 1ull);
    const uint32 PrevHist = CurrHist ^ 1u;
    FRHIBufferRef ActiveUBuf = UniformBuffers[Slot];

    FRDGTextureHandle DilatedVelTex = Builder.CreateTexture("TSR_DilatedVelocity",
        { InW, InH, 1, 1, EPixelFormat::R16G16B16A16_SFLOAT, ETextureUsageFlags::Storage | ETextureUsageFlags::Sampled });
    FRDGTextureHandle AlphaGuideTex = Builder.CreateTexture("TSR_LinearAlphaGuide",
        { InW, InH, 1, 1, EPixelFormat::R8_UNORM, ETextureUsageFlags::Storage | ETextureUsageFlags::Sampled });

    const bool bValidHist = !View.bResetTemporalHistory && bHistoryValid && bSlotInitialized[PrevHist];
    const ERHIAccess CurrInitAccess = bSlotInitialized[CurrHist] ? ERHIAccess::SRVCompute : ERHIAccess::Unknown;

    FRDGTextureHandle CurrColorH = Builder.RegisterExternalTexture("TSR_ColorHistCurr", ColorHistoryTextures[CurrHist], CurrInitAccess);
    FRDGTextureHandle CurrAlphaH = Builder.RegisterExternalTexture("TSR_AlphaHistCurr", CompactLinearAlphaHistory[CurrHist], CurrInitAccess);
    FRDGTextureHandle PrevColorH;
    FRDGTextureHandle PrevAlphaH;
    if (bValidHist)
    {
        PrevColorH = Builder.RegisterExternalTexture("TSR_ColorHistPrev", ColorHistoryTextures[PrevHist], ERHIAccess::SRVCompute);
        PrevAlphaH = Builder.RegisterExternalTexture("TSR_AlphaHistPrev", CompactLinearAlphaHistory[PrevHist], ERHIAccess::SRVCompute);
    }

    Builder.QueueTextureExtraction(CurrColorH, ERHIAccess::SRVCompute);
    Builder.QueueTextureExtraction(CurrAlphaH, ERHIAccess::SRVCompute);

    FTSRUniformGPU U{};
    U.InvViewProj.StoreFrom(View.InvViewProjMatrixUnjittered);
    U.PrevViewProj.StoreFrom(View.PrevViewProjMatrixUnjittered);
    U.JitterOffsetPixels = { -View.JitterOffset.X * 0.5f * static_cast<float>(InW), -View.JitterOffset.Y * 0.5f * static_cast<float>(InH) };
    U.InputWidth         = InW;
    U.InputHeight        = InH;
    U.OutputWidth        = OutW;
    U.OutputHeight       = OutH;
    U.HistorySharpness   = 0.5f;
    U.bHasHistory        = bValidHist ? 1u : 0u;

    FRDGBufferHandle UBufH = Builder.RegisterExternalBuffer("TSR_Uniform", ActiveUBuf, ERHIAccess::CopyDst);

    TArray<FRDGTextureUsage> DilateReads = {
        { InputSceneHDR, ERHIAccess::SRVCompute },
        { SceneDepth,    ERHIAccess::SRVCompute },
        { MotionVector,  ERHIAccess::SRVCompute }
    };
    if (ReactiveMask.IsValid()) DilateReads.push_back(FRDGTextureUsage{ ReactiveMask, ERHIAccess::SRVCompute });

    Builder.AddPass(
        "TSR_DilateVelocityAndLinearAlphaGuide",
        DilateReads,
        { { DilatedVelTex, ERHIAccess::UAVCompute }, { AlphaGuideTex, ERHIAccess::UAVCompute } },
        {},
        { { UBufH, ERHIAccess::CopyDst } },
        [this, U, ActiveUBuf, InputSceneHDR, SceneDepth, MotionVector, ReactiveMask, DilatedVelTex, AlphaGuideTex, InW, InH](FRDGPassExecuteContext& Ctx)
    {
        auto& Cmd = Ctx.RHICmdList;
        Cmd.UpdateBuffer(ActiveUBuf, &U, sizeof(U));

        FTSRPushConstants PC{};
        PC.UniformBufIdx          = ActiveUBuf->GetBindlessIndex();
        PC.InputHDRTexIdx         = Ctx.GetTexture(InputSceneHDR)->GetBindlessIndex();
        PC.SceneDepthTexIdx       = Ctx.GetTexture(SceneDepth)->GetBindlessIndex();
        PC.MotionVecTexIdx        = Ctx.GetTexture(MotionVector)->GetBindlessIndex();
        PC.ReactiveMaskTexIdx     = ReactiveMask.IsValid() ? Ctx.GetTexture(ReactiveMask)->GetBindlessIndex() : UINT32_MAX;
        PC.DilatedVelUavIdx       = Ctx.GetTexture(DilatedVelTex)->GetBindlessUAVIndex();
        PC.LinearAlphaGuideTexIdx = Ctx.GetTexture(AlphaGuideTex)->GetBindlessUAVIndex();
        PC.LinearSamplerIdx       = LinearClampSampler->GetBindlessIndex();

        Cmd.SetComputePipeline(DilateAndGuidePSO);
        Cmd.SetPushConstants(&PC, sizeof(PC));
        Cmd.Dispatch((InW + 7u) / 8u, (InH + 7u) / 8u, 1u);
    });

    TArray<FRDGTextureUsage> UpReads = {
        { InputSceneHDR, ERHIAccess::SRVCompute },
        { DilatedVelTex, ERHIAccess::SRVCompute },
        { AlphaGuideTex, ERHIAccess::SRVCompute }
    };
    if (bValidHist)
    {
        UpReads.push_back(FRDGTextureUsage{ PrevColorH, ERHIAccess::SRVCompute });
        UpReads.push_back(FRDGTextureUsage{ PrevAlphaH, ERHIAccess::SRVCompute });
    }

    Builder.AddPass(
        "TSR_HistoryUpdateAndUpscale",
        UpReads,
        { { CurrColorH, ERHIAccess::UAVCompute }, { CurrAlphaH, ERHIAccess::UAVCompute } },
        { { UBufH, ERHIAccess::SRVCompute } },
        {},
        [this, ActiveUBuf, InputSceneHDR, DilatedVelTex, AlphaGuideTex, PrevColorH, PrevAlphaH, CurrColorH, CurrAlphaH, bValidHist, CurrHist, OutW, OutH](FRDGPassExecuteContext& Ctx)
    {
        bSlotInitialized[CurrHist] = true;
        bHistoryValid = true;
        auto& Cmd = Ctx.RHICmdList;
        FTSRPushConstants PC{};
        PC.UniformBufIdx          = ActiveUBuf->GetBindlessIndex();
        PC.InputHDRTexIdx         = Ctx.GetTexture(InputSceneHDR)->GetBindlessIndex();
        PC.DilatedVelUavIdx       = Ctx.GetTexture(DilatedVelTex)->GetBindlessIndex();
        PC.LinearAlphaGuideTexIdx = Ctx.GetTexture(AlphaGuideTex)->GetBindlessIndex();
        PC.PrevColorHistTexIdx    = bValidHist ? Ctx.GetTexture(PrevColorH)->GetBindlessIndex() : UINT32_MAX;
        PC.PrevAlphaHistTexIdx    = bValidHist ? Ctx.GetTexture(PrevAlphaH)->GetBindlessIndex() : UINT32_MAX;
        PC.CurrColorHistUavIdx    = Ctx.GetTexture(CurrColorH)->GetBindlessUAVIndex();
        PC.CurrAlphaHistUavIdx    = Ctx.GetTexture(CurrAlphaH)->GetBindlessUAVIndex();
        PC.LinearSamplerIdx       = LinearClampSampler->GetBindlessIndex();

        Cmd.SetComputePipeline(HistoryUpscalePSO);
        Cmd.SetPushConstants(&PC, sizeof(PC));
        Cmd.Dispatch((OutW + 7u) / 8u, (OutH + 7u) / 8u, 1u);
    });

    return CurrColorH;
}
