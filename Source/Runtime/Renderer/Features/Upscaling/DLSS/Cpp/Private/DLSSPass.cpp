#include "DLSSPass.h"

FDLSSPass::FDLSSPass()
{
    Desc.TypeName = "DLSSPass";
    Desc.StageId = "TemporalAA";
    Desc.DisplayName = LOCTEXT("Pass_DLSS", "NVIDIA DLSS-SR / DLAA (NGX 硬件超分)");
    Desc.Category = LOCTEXT("Cat_PostProcess", "后处理");
    Desc.BriefDescription = LOCTEXT("Pass_DLSS_Brief",
        "基于 NVIDIA NGX SDK 的硬件 DLSS-SR 时域超分辨率与 DLAA 抗锯齿：支持双分辨率渲染（Quality / Balanced / Performance / UltraPerformance）与原生 1:1 DLAA；非 RTX 设备自动回退至 TAAPass。");
    Desc.Inputs = {
        { "ColorHDR",     LOCTEXT("Pin_HDR", "高动态光照颜色 (HDR)"), LOCTEXT("Pin_HDR_D", ""), EPassPinDirection::Input, EPassResourceKind::Texture2D, EPixelFormat::R16G16B16A16_SFLOAT },
        { "SceneDepth",   LOCTEXT("Pin_DLSS_Z", "场景深度"),          LOCTEXT("Pin_DLSS_Z_D", ""), EPassPinDirection::Input, EPassResourceKind::Texture2D, EPixelFormat::D32_SFLOAT },
        { "MotionVector", LOCTEXT("Pin_DLSS_MV", "运动矢量"),         LOCTEXT("Pin_DLSS_MV_D", ""), EPassPinDirection::Input, EPassResourceKind::Texture2D, EPixelFormat::R16G16_SFLOAT }
    };
    Desc.Outputs = {
        { "UpscaledHDR",  LOCTEXT("Pin_UpscaledHDR", "超分后 HDR"),   LOCTEXT("Pin_UpscaledHDR_D", ""), EPassPinDirection::Output, EPassResourceKind::Texture2D, EPixelFormat::R16G16B16A16_SFLOAT }
    };
}

bool FDLSSPass::Initialize(FDynamicRHI& RHI)
{
    return FNvidiaDLSSContext::Get().Initialize(RHI);
}

void FDLSSPass::Shutdown()
{
    FNvidiaDLSSContext::Get().Shutdown();
}

FPassMemoryFootprint FDLSSPass::GetMemoryFootprint(const FIntPoint& ViewportSize) const
{
    FPassMemoryFootprint FP;
    const uint64 Pixels = static_cast<uint64>(std::max(1, ViewportSize.X)) * static_cast<uint64>(std::max(1, ViewportSize.Y));
    FP.GpuTransientEstBytes = IsHardwareActive() ? (Pixels * 8ull) : 0ull;
    return FP;
}

FIntPoint FDLSSPass::GetRenderSize(const FIntPoint& DisplaySize) const
{
    if (!IsHardwareActive())
    {
        return DisplaySize;
    }
    auto& Ctx = FNvidiaDLSSContext::Get();
    return Ctx.GetOptimalSettings(DisplaySize, Ctx.GetQualityMode()).RenderSize;
}

FRDGTextureHandle FDLSSPass::AddToRDG(
    FRDGBuilder& Builder,
    FRDGTextureHandle ColorHDR,
    const FGBufferTargets& GBuffer,
    const FSceneView& RenderView,
    const FIntPoint& DisplaySize)
{
    if (!IsHardwareActive() || !ColorHDR.IsValid() || !GBuffer.SceneDepth.IsValid() || !GBuffer.MotionVector.IsValid())
    {
        return FRDGTextureHandle{};
    }

    const uint32 OutW = static_cast<uint32>(std::max(1, DisplaySize.X));
    const uint32 OutH = static_cast<uint32>(std::max(1, DisplaySize.Y));
    const uint32 RenW = static_cast<uint32>(std::max(1, RenderView.ViewportSize.X));
    const uint32 RenH = static_cast<uint32>(std::max(1, RenderView.ViewportSize.Y));

    FRDGTextureHandle OutTex = Builder.CreateTexture("DLSS_OutputHDR",
        { OutW, OutH, 1, 1, EPixelFormat::R16G16B16A16_SFLOAT,
          ETextureUsageFlags::Storage | ETextureUsageFlags::Sampled | ETextureUsageFlags::TransferDst });

    auto& DlssCtx = FNvidiaDLSSContext::Get();
    const EDLSSQualityMode Quality = DlssCtx.GetQualityMode();
    const float Sharpness = DlssCtx.GetSharpness();
    const bool bReset = DlssCtx.ConsumeHistoryReset();
    const FVector2D JitterPx(
        -(RenderView.JitterOffset.X * 0.5f * static_cast<float>(RenW)),
        -(RenderView.JitterOffset.Y * 0.5f * static_cast<float>(RenH)));
    const FVector2D MVScale(
        -static_cast<float>(RenW),
        -static_cast<float>(RenH));

    Builder.AddPass("NVIDIA_DLSS_SR_Evaluate",
        { { ColorHDR, ERHIAccess::SRVCompute },
          { GBuffer.SceneDepth, ERHIAccess::SRVCompute },
          { GBuffer.MotionVector, ERHIAccess::SRVCompute } },
        { { OutTex, ERHIAccess::UAVCompute | ERHIAccess::CopyDst } },
        [ColorHDR, GBuffer, OutTex, RenW, RenH, OutW, OutH, JitterPx, MVScale, Sharpness, bReset, Quality](FRDGPassExecuteContext& Ctx)
    {
        FDLSSSuperResEvalDesc Eval{};
        Eval.ColorInput     = Ctx.GetTexture(ColorHDR);
        Eval.ColorOutput    = Ctx.GetTexture(OutTex);
        Eval.Depth          = Ctx.GetTexture(GBuffer.SceneDepth);
        Eval.MotionVectors  = Ctx.GetTexture(GBuffer.MotionVector);
        Eval.RenderSize     = { static_cast<int32>(RenW), static_cast<int32>(RenH) };
        Eval.OutputSize     = { static_cast<int32>(OutW), static_cast<int32>(OutH) };
        Eval.JitterOffsetPx = JitterPx;
        Eval.MVScale        = MVScale;
        Eval.Sharpness      = Sharpness;
        Eval.bReset         = bReset;
        Eval.Quality        = Quality;

        Ctx.RHICmdList.ExecuteCustomNative([Eval](void* VkCmd)
        {
            FNvidiaDLSSContext::Get().EvaluateSuperResolution(VkCmd, Eval);
        });
    });

    return OutTex;
}
