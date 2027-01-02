#include "TAAPass.h"
#include "DynamicRHI.h"
#include "ShaderCompiler.h"

#include <cstring>

namespace
{
    struct FTAAViewGPU
    {
        float InvViewProjUnjittered[16];  //   0..63
        float PrevViewProjUnjittered[16]; //  64..127
    };
    static_assert(sizeof(FTAAViewGPU) == 128, "FTAAViewGPU must be 128 bytes");

    struct FTAAResolvePC
    {
        uint32 ViewBufIdx;
        uint32 CurrHDRIdx;
        uint32 HistoryHDRIdx;
        uint32 MotionVecIdx;
        uint32 DepthIdx;
        uint32 OutHistoryUavIdx;
        uint32 LinearSamplerIdx;
        uint32 NearestSamplerIdx;
        uint32 ViewportWidth;
        uint32 ViewportHeight;
        uint32 bHasHistory;
        float  HistoryWeight;
        float  JitterPxX;
        float  JitterPxY;
    };
    static_assert(sizeof(FTAAResolvePC) == 56, "FTAAResolvePC must be 56 bytes");

    struct FTAASharpenPC
    {
        uint32 InputHDRIdx;
        uint32 OutHDRUavIdx;
        uint32 ViewportWidth;
        uint32 ViewportHeight;
        float  Sharpness;
        uint32 Pad[3];
    };
    static_assert(sizeof(FTAASharpenPC) == 32, "FTAASharpenPC must be 32 bytes");
}

FTAAPass::FTAAPass()
{
    Desc.TypeName = "TAAPass";
    Desc.StageId = "TemporalAA";
    Desc.DisplayName = LOCTEXT("Pass_TAA", "时域抗锯齿阶段: TAA + RCAS");
    Desc.Category = LOCTEXT("Cat_TemporalAA", "时域抗锯齿");
    Desc.BriefDescription = LOCTEXT("Pass_TAA_Brief",
        "基于 Halton(2,3) 亚像素抖动与无抖动全场景运动向量，在可逆 Karis 色调 YCoCg 空间执行 5-tap Catmull-Rom 历史重投影与方差裁剪，并内置轻量化 RCAS 锐化。");
    Desc.Inputs = {
        { "FinalHDR",     LOCTEXT("Pin_HDR", "高动态光照颜色 (HDR)"), LOCTEXT("Pin_HDR_D", "合成/大气/粒子后的 HDR 画面"), EPassPinDirection::Input, EPassResourceKind::Texture2D, EPixelFormat::R16G16B16A16_SFLOAT },
        { "MotionVector", LOCTEXT("Pin_MV", "运动向量"),              LOCTEXT("Pin_MV_D", "无抖动屏幕空间速度场"),       EPassPinDirection::Input, EPassResourceKind::Texture2D, EPixelFormat::R16G16_SFLOAT },
        { "SceneDepth",   LOCTEXT("Pin_Depth", "场景深度 (D32F)"),    LOCTEXT("Pin_Depth_D", "反向 Z 硬件深度缓冲"),      EPassPinDirection::Input, EPassResourceKind::Texture2D, EPixelFormat::D32_SFLOAT }
    };
    Desc.Outputs = {
        { "TemporalAAHDR", LOCTEXT("Pin_TAAHDR", "TAA 抗锯齿 HDR"), LOCTEXT("Pin_TAAHDR_D", "时域稳定且经 RCAS 锐化的 HDR 画面"), EPassPinDirection::Output, EPassResourceKind::Texture2D, EPixelFormat::R16G16B16A16_SFLOAT }
    };
    Desc.PrivateResources = {
        { "TAAHistory[2]", LOCTEXT("Res_TAAHist", "双缓冲 TAA 历史帧"), EPassResourceKind::Texture2D, "全分辨率 RGBA16F ×2", 0, 16 * 1024 * 1024, true }
    };
}

FPassMemoryFootprint FTAAPass::GetMemoryFootprint(const FIntPoint& ViewportSize) const
{
    const uint64 Pixels = static_cast<uint64>(std::max(1, ViewportSize.X)) * static_cast<uint64>(std::max(1, ViewportSize.Y));
    FPassMemoryFootprint FP;
    FP.CpuPersistentBytes = 0;
    FP.GpuPersistentBytes = Pixels * 8ull * 2ull; // Double-buffered RGBA16F history
    FP.GpuTransientEstBytes = Pixels * 8ull;     // Sharpened output HDR
    return FP;
}

bool FTAAPass::Initialize(FDynamicRHI& RHI)
{
    LinearClampSampler  = RHI.CreateSampler({ ESamplerFilter::Linear,  ESamplerAddressMode::ClampToEdge, 1.0f });
    NearestClampSampler = RHI.CreateSampler({ ESamplerFilter::Nearest, ESamplerAddressMode::ClampToEdge, 1.0f });

    auto& SCM = FShaderCompilerManager::Get();
    const auto ResolveOut = SCM.CompileShader({ "/Features/TemporalAA/TAAResolve.usf", "ResolveCS", EShaderFrequency::Compute });
    const auto SharpenOut = SCM.CompileShader({ "/Features/TemporalAA/TAASharpen.usf", "SharpenCS", EShaderFrequency::Compute });
    if (!ResolveOut.bSuccess || !SharpenOut.bSuccess)
    {
        return false;
    }

    ResolvePSO = RHI.CreateComputePipelineState(
        RHI.CreateShader(EShaderFrequency::Compute, ResolveOut.SpirvBytes, "ResolveCS", "TAA_ResolveCS"), "TAA_ResolvePSO");
    SharpenPSO = RHI.CreateComputePipelineState(
        RHI.CreateShader(EShaderFrequency::Compute, SharpenOut.SpirvBytes, "SharpenCS", "TAA_SharpenCS"), "TAA_SharpenPSO");

    for (uint32 i = 0; i < GMaxFramesInFlight; ++i)
    {
        ViewBuffers[i] = RHI.CreateBuffer({
            sizeof(FTAAViewGPU), sizeof(FTAAViewGPU),
            EBufferUsageFlags::StorageBuffer | EBufferUsageFlags::CpuVisible,
            FString("TAA_View_") + std::to_string(i)
        });
    }

    return LinearClampSampler && NearestClampSampler && ResolvePSO && SharpenPSO && ViewBuffers[0];
}

void FTAAPass::ResetHistoryResources()
{
    for (uint32 i = 0; i < 2; ++i)
    {
        HistoryTextures[i].reset();
        bHistoryValid[i] = false;
    }
    HistoryIdx = 0;
    CachedSize = { 0, 0 };
}

void FTAAPass::Shutdown()
{
    ResetHistoryResources();
    for (uint32 i = 0; i < GMaxFramesInFlight; ++i)
    {
        ViewBuffers[i].reset();
    }
    SharpenPSO.reset();
    ResolvePSO.reset();
    NearestClampSampler.reset();
    LinearClampSampler.reset();
}

void FTAAPass::EnsureHistoryResources(FDynamicRHI& RHI, uint32 W, uint32 H)
{
    if (HistoryTextures[0] && HistoryTextures[1] &&
        CachedSize.X == static_cast<int32>(W) &&
        CachedSize.Y == static_cast<int32>(H))
    {
        return;
    }
    ResetHistoryResources();

    FRHITextureDesc D;
    D.Width = W;
    D.Height = H;
    D.Depth = 1;
    D.MipLevels = 1;
    D.Format = EPixelFormat::R16G16B16A16_SFLOAT;
    D.Usage = ETextureUsageFlags::Storage | ETextureUsageFlags::Sampled;
    for (uint32 i = 0; i < 2; ++i)
    {
        D.DebugName = FString("TAA_History_") + std::to_string(i);
        HistoryTextures[i] = RHI.CreateTexture2D(D);
    }
    CachedSize = { static_cast<int32>(W), static_cast<int32>(H) };
    HistoryIdx = 0;
}

FRDGTextureHandle FTAAPass::AddToRDG(
    FRDGBuilder& Builder,
    FRDGTextureHandle InputHDR,
    const FGBufferTargets& GBuffer,
    const FSceneView& View,
    uint64 FrameIndex,
    const FIntPoint* OptionalDisplaySize)
{
    if (!GDynamicRHI || !ResolvePSO || !SharpenPSO || !InputHDR.IsValid())
    {
        return InputHDR;
    }

    const uint32 W = static_cast<uint32>(std::max(1, View.ViewportSize.X));
    const uint32 H = static_cast<uint32>(std::max(1, View.ViewportSize.Y));
    EnsureHistoryResources(*GDynamicRHI, W, H);

    const uint32 PrevIdx = HistoryIdx;
    const uint32 CurrIdx = 1u - HistoryIdx;
    const bool bHasPrev = !View.bResetTemporalHistory && bHistoryValid[PrevIdx] && (PrevIdx != CurrIdx) && (HistoryTextures[PrevIdx] != nullptr);
    if (!HistoryTextures[CurrIdx])
    {
        return InputHDR;
    }

    FRDGTextureHandle PrevHistH;
    if (bHasPrev)
    {
        PrevHistH = Builder.RegisterExternalTexture("TAAHistory_Prev", HistoryTextures[PrevIdx], ERHIAccess::SRVCompute);
    }
    FRDGTextureHandle CurrHistH = Builder.RegisterExternalTexture(
        "TAAHistory_Curr", HistoryTextures[CurrIdx],
        bHistoryValid[CurrIdx] ? ERHIAccess::SRVCompute : ERHIAccess::Unknown);
    Builder.QueueTextureExtraction(CurrHistH, ERHIAccess::SRVCompute);

    const uint32 Slot = static_cast<uint32>(FrameIndex % GMaxFramesInFlight);
    FRHIBufferRef ActiveViewBuf = ViewBuffers[Slot];
    FTAAViewGPU ViewData{};
    std::memcpy(ViewData.InvViewProjUnjittered, View.InvViewProjMatrixUnjittered.Data(), 64);
    std::memcpy(ViewData.PrevViewProjUnjittered, View.PrevViewProjMatrixUnjittered.Data(), 64);
    const float JitterPxX = -View.JitterOffset.X * 0.5f * static_cast<float>(W);
    const float JitterPxY = -View.JitterOffset.Y * 0.5f * static_cast<float>(H);

    TArray<FRDGTextureUsage> ResolveReads = {
        { InputHDR,             ERHIAccess::SRVCompute },
        { GBuffer.MotionVector, ERHIAccess::SRVCompute },
        { GBuffer.SceneDepth,   ERHIAccess::SRVCompute }
    };
    if (bHasPrev)
    {
        ResolveReads.push_back({ PrevHistH, ERHIAccess::SRVCompute });
    }

    const float ClampedWeight = std::clamp(HistoryWeight, 0.0f, 0.98f);
    Builder.AddPass("TAA_Resolve", ResolveReads, { { CurrHistH, ERHIAccess::UAVCompute } },
        [this, InputHDR, GBuffer, PrevHistH, CurrHistH, ActiveViewBuf, ViewData, W, H, bHasPrev, ClampedWeight, CurrIdx, JitterPxX, JitterPxY](FRDGPassExecuteContext& Ctx)
    {
        bHistoryValid[CurrIdx] = true;
        HistoryIdx = CurrIdx;
        auto& Cmd = Ctx.RHICmdList;
        if (ActiveViewBuf)
        {
            Cmd.UpdateBuffer(ActiveViewBuf, &ViewData, sizeof(ViewData));
        }

        const uint32 CurrIdxBind = Ctx.GetTexture(InputHDR)->GetBindlessIndex();
        FTAAResolvePC PC{};
        PC.ViewBufIdx        = ActiveViewBuf ? ActiveViewBuf->GetBindlessIndex() : 0u;
        PC.CurrHDRIdx        = CurrIdxBind;
        PC.HistoryHDRIdx     = bHasPrev ? Ctx.GetTexture(PrevHistH)->GetBindlessIndex() : CurrIdxBind;
        PC.MotionVecIdx      = Ctx.GetTexture(GBuffer.MotionVector)->GetBindlessIndex();
        PC.DepthIdx          = Ctx.GetTexture(GBuffer.SceneDepth)->GetBindlessIndex();
        PC.OutHistoryUavIdx  = Ctx.GetTexture(CurrHistH)->GetBindlessUAVIndex();
        PC.LinearSamplerIdx  = LinearClampSampler->GetBindlessIndex();
        PC.NearestSamplerIdx = NearestClampSampler->GetBindlessIndex();
        PC.ViewportWidth     = W;
        PC.ViewportHeight    = H;
        PC.bHasHistory       = bHasPrev ? 1u : 0u;
        PC.HistoryWeight     = ClampedWeight;
        PC.JitterPxX         = JitterPxX;
        PC.JitterPxY         = JitterPxY;

        Cmd.SetComputePipeline(ResolvePSO);
        Cmd.SetPushConstants(&PC, sizeof(PC));
        Cmd.Dispatch((W + 7u) / 8u, (H + 7u) / 8u, 1u);
    });

    const uint32 OutW = OptionalDisplaySize ? static_cast<uint32>(std::max(1, OptionalDisplaySize->X)) : W;
    const uint32 OutH = OptionalDisplaySize ? static_cast<uint32>(std::max(1, OptionalDisplaySize->Y)) : H;
    const bool bNeedUpscale = (OutW != W || OutH != H);
    const float ClampedSharpness = std::clamp(Sharpness, 0.0f, 1.0f);
    if (ClampedSharpness <= 0.001f && !bNeedUpscale)
    {
        return CurrHistH;
    }

    FRDGTextureHandle OutHDR = Builder.CreateTexture(
        "TemporalAAHDR",
        { OutW, OutH, 1, 1, EPixelFormat::R16G16B16A16_SFLOAT, ETextureUsageFlags::Storage | ETextureUsageFlags::Sampled });

    Builder.AddPass("TAA_RCAS",
        { { CurrHistH, ERHIAccess::SRVCompute } },
        { { OutHDR, ERHIAccess::UAVCompute } },
        [this, CurrHistH, OutHDR, OutW, OutH, bNeedUpscale, ClampedSharpness](FRDGPassExecuteContext& Ctx)
    {
        auto& Cmd = Ctx.RHICmdList;
        FTAASharpenPC PC{};
        PC.InputHDRIdx    = Ctx.GetTexture(CurrHistH)->GetBindlessIndex();
        PC.OutHDRUavIdx   = Ctx.GetTexture(OutHDR)->GetBindlessUAVIndex();
        PC.ViewportWidth  = OutW;
        PC.ViewportHeight = OutH;
        PC.Sharpness      = ClampedSharpness;
        PC.Pad[0]         = LinearClampSampler ? LinearClampSampler->GetBindlessIndex() : 0u;
        PC.Pad[1]         = bNeedUpscale ? 1u : 0u;
        PC.Pad[2]         = 0u;

        Cmd.SetComputePipeline(SharpenPSO);
        Cmd.SetPushConstants(&PC, sizeof(PC));
        Cmd.Dispatch((OutW + 7u) / 8u, (OutH + 7u) / 8u, 1u);
    });

    return OutHDR;
}
