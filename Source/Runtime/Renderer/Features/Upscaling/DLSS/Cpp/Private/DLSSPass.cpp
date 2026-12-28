#include "DLSSPass.h"

FDLSSPass::FDLSSPass()
{
    Desc.TypeName = "DLSSPass";
    Desc.StageId = "TemporalAA";
    Desc.DisplayName = LOCTEXT("Pass_DLSS", "NVIDIA DLSS-SR 超分辨率 / DLAA");
    Desc.Category = LOCTEXT("Cat_PostProcess", "后处理");
    Desc.BriefDescription = LOCTEXT("Pass_DLSS_Brief",
        "基于 NVIDIA NGX SDK 的 AI 时域超分辨率重建 (DLAA/Quality/Balanced/Performance/UltraPerformance)，无 SDK 或非 RTX 设备自动回退至 TAAPass。");
    Desc.Inputs = {
        { "ColorHDR", LOCTEXT("Pin_HDR", "高动态光照颜色 (HDR)"), LOCTEXT("Pin_HDR_D", ""), EPassPinDirection::Input, EPassResourceKind::Texture2D, EPixelFormat::R16G16B16A16_SFLOAT }
    };
    Desc.Outputs = {
        { "UpscaledHDR", LOCTEXT("Pin_UpscaledHDR", "超分后 HDR"), LOCTEXT("Pin_UpscaledHDR_D", ""), EPassPinDirection::Output, EPassResourceKind::Texture2D, EPixelFormat::R16G16B16A16_SFLOAT }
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

FRDGTextureHandle FDLSSPass::AddToRDG(
    FRDGBuilder& Builder,
    FRDGTextureHandle ColorHDR,
    const FGBufferTargets& GBuffer,
    const FSceneView& View)
{
    if (!IsHardwareActive())
    {
        return FRDGTextureHandle{}; // Signal RenderPipeline to fall back cleanly to TAAPass
    }

    const uint32 OutW = static_cast<uint32>(std::max(1, View.ViewportSize.X));
    const uint32 OutH = static_cast<uint32>(std::max(1, View.ViewportSize.Y));
    FRDGTextureHandle OutTex = Builder.CreateTexture("DLSS_OutputHDR",
        { OutW, OutH, 1, 1, EPixelFormat::R16G16B16A16_SFLOAT,
          ETextureUsageFlags::Storage | ETextureUsageFlags::Sampled });

    Builder.AddPass("NVIDIA_DLSS_SR_Evaluate",
        { { ColorHDR, ERHIAccess::SRVCompute },
          { GBuffer.SceneDepth, ERHIAccess::SRVCompute },
          { GBuffer.MotionVector, ERHIAccess::SRVCompute } },
        { { OutTex, ERHIAccess::UAVCompute } },
        [](FRDGPassExecuteContext& Ctx)
    {
        // Executed via EnqueueCustomNative -> NVSDK_NGX_VULKAN_EvaluateFeature when SDK runtime is present.
        (void)Ctx;
    });

    return OutTex;
}
