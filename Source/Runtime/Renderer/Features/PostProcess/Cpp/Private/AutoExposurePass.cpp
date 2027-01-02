#include "AutoExposurePass.h"
#include "DynamicRHI.h"
#include "ShaderCompiler.h"
#include <cstring>

namespace
{
    constexpr uint32 kHistogramBinCount = 256u;

    struct FExposureHistogramPC
    {
        uint32 SceneHDRTexIdx;
        uint32 HistogramBufIdx;
        uint32 ExposureStateBufIdx;
        uint32 ViewportWidth;
        uint32 ViewportHeight;
        float LowPercentile;
        float HighPercentile;
        float KeyValueEV;
        float MinLogLum;
        float InvLogLumRange;
        float AdaptationSpeedUp;
        float AdaptationSpeedDown;
        float DeltaTimeSec;
        float MinExposure;
        float MaxExposure;
        uint32 bResetHistory;
    };
    static_assert(sizeof(FExposureHistogramPC) == 64, "FExposureHistogramPC must be 64 bytes");
}

FAutoExposurePass::FAutoExposurePass()
{
    Desc.TypeName = "AutoExposurePass";
    Desc.StageId = "EyeAdaptation";
    Desc.DisplayName = LOCTEXT("Pass_AutoExposure", "自动曝光: 256 桶 EV100 亮度直方图");
    Desc.Category = LOCTEXT("Cat_PostProcess", "后处理");
    Desc.BriefDescription = LOCTEXT("Pass_AutoExposure_Brief",
        "基于 Shared-Memory 256 桶对数亮度直方图（中心加权 + 分位数裁剪）计算场景平均亮度与指数时域适应曝光倍率，并直接驱动 ToneMappingPass。");
    Desc.Inputs = {
        { "SceneHDR", LOCTEXT("Pin_HDR", "高动态光照颜色 (HDR)"), LOCTEXT("Pin_HDR_D", "待统计亮度的线性 HDR"), EPassPinDirection::Input, EPassResourceKind::Texture2D, EPixelFormat::R16G16B16A16_SFLOAT }
    };
    Desc.Outputs = {
        { "ExposureStateBuffer", LOCTEXT("Pin_ExpState", "自动曝光状态缓冲"), LOCTEXT("Pin_ExpState_D", "32B FAutoExposureStateGPU"), EPassPinDirection::Output, EPassResourceKind::Buffer }
    };
    Desc.PrivateResources = {
        { "AutoExposure_Histogram", LOCTEXT("Res_AEHist", "256 桶亮度直方图"), EPassResourceKind::Buffer, "256 × 4B", 0, kHistogramBinCount * sizeof(FUIntElemGPU), true },
        { "AutoExposure_State",     LOCTEXT("Res_AEState", "曝光适应状态"),    EPassResourceKind::Buffer, "32B",      0, sizeof(FAutoExposureStateGPU), true }
    };
}

FPassMemoryFootprint FAutoExposurePass::GetMemoryFootprint(const FIntPoint& /*ViewportSize*/) const
{
    FPassMemoryFootprint FP{};
    FP.GpuPersistentBytes = kHistogramBinCount * sizeof(FUIntElemGPU) +
                            sizeof(FAutoExposureStateGPU) * (1u + GMaxFramesInFlight);
    return FP;
}

void FAutoExposurePass::ResetHistoryResources()
{
    bPendingReset = true;
}

bool FAutoExposurePass::Initialize(FDynamicRHI& RHI)
{
    auto& SCM = FShaderCompilerManager::Get();
    const auto HistOut  = SCM.CompileShader({ "/Features/PostProcess/AutoExposureHistogram.usf", "BuildExposureHistogramCS", EShaderFrequency::Compute });
    const auto AdaptOut = SCM.CompileShader({ "/Features/PostProcess/AutoExposureHistogram.usf", "AdaptExposureCS",          EShaderFrequency::Compute });
    if (!HistOut.bSuccess || !AdaptOut.bSuccess)
    {
        return false;
    }

    BuildHistogramPSO = RHI.CreateComputePipelineState(
        RHI.CreateShader(EShaderFrequency::Compute, HistOut.SpirvBytes, "BuildExposureHistogramCS", "AutoExposure_BuildHistCS"),
        "AutoExposure_BuildHistPSO");
    AdaptExposurePSO = RHI.CreateComputePipelineState(
        RHI.CreateShader(EShaderFrequency::Compute, AdaptOut.SpirvBytes, "AdaptExposureCS", "AutoExposure_AdaptCS"),
        "AutoExposure_AdaptPSO");

    TArray<uint32> ZeroHist(kHistogramBinCount, 0u);
    HistogramBuffer = RHI.CreateBuffer(
        { kHistogramBinCount * sizeof(FUIntElemGPU), sizeof(FUIntElemGPU),
          EBufferUsageFlags::StorageBuffer | EBufferUsageFlags::TransferDst,
          "AutoExposure_Histogram" },
        ZeroHist.data());

    const float LogRange = std::max(0.5f, MaxLogLum - MinLogLum);
    FAutoExposureStateGPU InitState{};
    InitState.CurrentExposureScale = 1.0f;
    InitState.TargetEV100 = 0.0f;
    InitState.MinLogLum = MinLogLum;
    InitState.InvLogLumRange = 1.0f / LogRange;
    InitState.AdaptationSpeedUp = AdaptationSpeedUp;
    InitState.AdaptationSpeedDown = AdaptationSpeedDown;
    InitState.DeltaTimeSec = 1.0f / 60.0f;
    InitState.TotalWeightedPixels = 0u;

    ExposureStateBuffer = RHI.CreateBuffer(
        { sizeof(FAutoExposureStateGPU), sizeof(FAutoExposureStateGPU),
          EBufferUsageFlags::StorageBuffer | EBufferUsageFlags::TransferDst | EBufferUsageFlags::TransferSrc,
          "AutoExposure_State" },
        &InitState);

    for (uint32 i = 0; i < GMaxFramesInFlight; ++i)
    {
        ReadbackBuffers[i] = RHI.CreateBuffer({
            sizeof(FAutoExposureStateGPU), sizeof(FAutoExposureStateGPU),
            EBufferUsageFlags::StorageBuffer | EBufferUsageFlags::TransferDst | EBufferUsageFlags::CpuVisible,
            FString("AutoExposure_Readback_") + std::to_string(i)
        });
        bReadbackValid[i] = false;
    }

    bHistogramInitialized = false;
    bExposureStateInitialized = false;
    bPendingReset = true;
    LastWrittenReadbackSlot = 0;
    return BuildHistogramPSO && AdaptExposurePSO && HistogramBuffer && ExposureStateBuffer && ReadbackBuffers[0];
}

void FAutoExposurePass::Shutdown()
{
    for (uint32 i = 0; i < GMaxFramesInFlight; ++i)
    {
        ReadbackBuffers[i].reset();
        bReadbackValid[i] = false;
    }
    ExposureStateBuffer.reset();
    HistogramBuffer.reset();
    AdaptExposurePSO.reset();
    BuildHistogramPSO.reset();
    bHistogramInitialized = false;
    bExposureStateInitialized = false;
    bPendingReset = true;
}

bool FAutoExposurePass::GetLastReadbackState(FAutoExposureStateGPU& OutState) const
{
    std::lock_guard<std::mutex> Lock(ReadbackMutex);
    const uint32 PrevSlot = (LastWrittenReadbackSlot + GMaxFramesInFlight - 1u) % GMaxFramesInFlight;
    const uint32 Candidate = bReadbackValid[PrevSlot] ? PrevSlot : LastWrittenReadbackSlot;
    if (!bReadbackValid[Candidate] || !ReadbackBuffers[Candidate])
    {
        return false;
    }
    const void* Mapped = ReadbackBuffers[Candidate]->GetMappedData();
    if (!Mapped)
    {
        return false;
    }
    std::memcpy(&OutState, Mapped, sizeof(FAutoExposureStateGPU));
    return true;
}

FRDGBufferHandle FAutoExposurePass::AddToRDG(
    FRDGBuilder& Builder,
    FRDGTextureHandle SceneHDR,
    const FSceneView& View,
    uint64 FrameIndex,
    ERHIQueueType QueueType)
{
    if (!BuildHistogramPSO || !AdaptExposurePSO || !HistogramBuffer || !ExposureStateBuffer || !SceneHDR.IsValid())
    {
        return {};
    }

    const FRHITextureDesc SrcDesc = Builder.GetTextureDesc(SceneHDR);
    const uint32 W = (SrcDesc.Width > 0u) ? SrcDesc.Width : static_cast<uint32>(std::max(1, View.ViewportSize.X));
    const uint32 H = (SrcDesc.Height > 0u) ? SrcDesc.Height : static_cast<uint32>(std::max(1, View.ViewportSize.Y));
    const uint32 Slot = static_cast<uint32>(FrameIndex % GMaxFramesInFlight);

    const float RawDt = View.TimeSeconds - View.PrevTimeSeconds;
    const float Dt = std::clamp((RawDt > 1e-6f) ? RawDt : (1.0f / 60.0f), 0.001f, 0.1f);
    const float LogRange = std::max(0.5f, MaxLogLum - MinLogLum);
    const float MinExp = std::max(0.05f, MinExposure);
    const float MaxExp = std::max(MinExp, MaxExposure);

    FExposureHistogramPC PC{};
    PC.ViewportWidth       = W;
    PC.ViewportHeight      = H;
    PC.LowPercentile       = std::clamp(LowPercentile, 0.01f, 0.45f);
    PC.HighPercentile      = std::clamp(HighPercentile, 0.55f, 0.99f);
    PC.KeyValueEV          = std::max(0.05f, KeyValueEV);
    PC.MinLogLum           = MinLogLum;
    PC.InvLogLumRange      = 1.0f / LogRange;
    PC.AdaptationSpeedUp   = std::max(0.5f, AdaptationSpeedUp);
    PC.AdaptationSpeedDown = std::max(0.5f, AdaptationSpeedDown);
    PC.DeltaTimeSec        = Dt;
    PC.MinExposure         = MinExp;
    PC.MaxExposure         = MaxExp;
    const bool bResetNow   = bPendingReset || View.bResetTemporalHistory;
    PC.bResetHistory       = bResetNow ? 1u : 0u;

    FRDGBufferHandle HistH = Builder.RegisterExternalBuffer(
        "AutoExposure_Histogram", HistogramBuffer,
        bHistogramInitialized ? ERHIAccess::UAVCompute : ERHIAccess::Unknown);
    Builder.QueueBufferExtraction(HistH, ERHIAccess::UAVCompute);

    FRDGBufferHandle StateH = Builder.RegisterExternalBuffer(
        "AutoExposure_State", ExposureStateBuffer,
        bExposureStateInitialized ? ERHIAccess::SRVGraphics : ERHIAccess::Unknown);
    Builder.QueueBufferExtraction(StateH, ERHIAccess::SRVGraphics);

    FRDGBuilder::FRDGStageScope StageScope(Builder, "EyeAdaptation", QueueType);

    // Always clear histogram before accumulation so a skipped Adapt pass never corrupts the next frame
    Builder.AddPass("AutoExposure_ClearHistogram",
        {}, {},
        {}, { { HistH, ERHIAccess::CopyDst } },
        [this](FRDGPassExecuteContext& Ctx)
    {
        Ctx.RHICmdList.FillBuffer(HistogramBuffer, 0, kHistogramBinCount * sizeof(FUIntElemGPU), 0u);
    });

    Builder.AddPass("AutoExposure_BuildHistogram",
        { { SceneHDR, ERHIAccess::SRVCompute } }, {},
        {}, { { HistH, ERHIAccess::UAVCompute } },
        [this, SceneHDR, PC, W, H](FRDGPassExecuteContext& Ctx) mutable
    {
        auto& Cmd = Ctx.RHICmdList;
        Cmd.SetComputePipeline(BuildHistogramPSO);
        PC.SceneHDRTexIdx      = Ctx.GetTexture(SceneHDR)->GetBindlessIndex();
        PC.HistogramBufIdx     = HistogramBuffer->GetBindlessIndex();
        PC.ExposureStateBufIdx = ExposureStateBuffer->GetBindlessIndex();
        Cmd.SetPushConstants(&PC, sizeof(PC));
        Cmd.Dispatch((W + 15u) / 16u, (H + 15u) / 16u, 1u);
    });

    Builder.AddPass("AutoExposure_Adapt",
        {}, {},
        {}, { { HistH, ERHIAccess::UAVCompute }, { StateH, ERHIAccess::UAVCompute } },
        [this, PC](FRDGPassExecuteContext& Ctx) mutable
    {
        auto& Cmd = Ctx.RHICmdList;
        Cmd.SetComputePipeline(AdaptExposurePSO);
        PC.SceneHDRTexIdx      = 0u;
        PC.HistogramBufIdx     = HistogramBuffer->GetBindlessIndex();
        PC.ExposureStateBufIdx = ExposureStateBuffer->GetBindlessIndex();
        Cmd.SetPushConstants(&PC, sizeof(PC));
        Cmd.Dispatch(1u, 1u, 1u);
    });

    FRHIBufferRef ActiveReadback = ReadbackBuffers[Slot];
    if (ActiveReadback)
    {
        FRDGBufferHandle ReadbackH = Builder.RegisterExternalBuffer(
            "AutoExposure_Readback", ActiveReadback, ERHIAccess::CopyDst);
        Builder.QueueBufferExtraction(ReadbackH, ERHIAccess::CopyDst);
        Builder.AddPass("AutoExposure_Readback",
            {}, {},
            { { StateH, ERHIAccess::CopySrc } },
            { { ReadbackH, ERHIAccess::CopyDst } },
            [this, ActiveReadback](FRDGPassExecuteContext& Ctx)
        {
            Ctx.RHICmdList.CopyBuffer(ExposureStateBuffer, 0, ActiveReadback, 0, sizeof(FAutoExposureStateGPU));
        }, /*bNeverCull=*/true);
        {
            std::lock_guard<std::mutex> Lock(ReadbackMutex);
            bReadbackValid[Slot] = true;
            LastWrittenReadbackSlot = Slot;
        }
    }

    bHistogramInitialized = true;
    bExposureStateInitialized = true;
    bPendingReset = false;
    return StateH;
}
