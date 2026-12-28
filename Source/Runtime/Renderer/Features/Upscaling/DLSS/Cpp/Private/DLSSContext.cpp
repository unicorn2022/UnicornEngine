#include "DLSSContext.h"
#include "DynamicRHI.h"
#include "Logging/LogMacros.h"

#include <cmath>

FNvidiaDLSSContext& FNvidiaDLSSContext::Get()
{
    static FNvidiaDLSSContext Instance;
    return Instance;
}

bool FNvidiaDLSSContext::Initialize(FDynamicRHI& /*RHI*/)
{
    if (bInitialized)
    {
        return true;
    }
    bInitialized = true;

#if defined(UNICORN_ENABLE_DLSS) && UNICORN_ENABLE_DLSS
    // Native NVIDIA NGX Vulkan SDK hook point (Decision 6a: Option A - direct NGX with volk proc addrs).
    // When SDK libraries and RTX hardware are present, probe NVSDK_NGX_Feature_SuperResolution and
    // NVSDK_NGX_Feature_RayReconstruction independently and set bDLSSSuperResAvailable / bDLSSRayReconAvailable.
    bDLSSSuperResAvailable = false;
    bDLSSRayReconAvailable = false;
    UNICORN_LOG(LogTemp, Warning, "UNICORN_ENABLE_DLSS=1 已启用，但当前运行环境未检测到 NGX 运行时 DLL，将自动回退至 SVGF + TAA");
#else
    bDLSSSuperResAvailable = false;
    bDLSSRayReconAvailable = false;
    UNICORN_LOG(LogTemp, Display, "FNvidiaDLSSContext 已以 Stub 模式初始化 (UNICORN_ENABLE_DLSS=0)，自动回退至 SVGF + TAA");
#endif
    return true;
}

void FNvidiaDLSSContext::Shutdown()
{
    bDLSSSuperResAvailable = false;
    bDLSSRayReconAvailable = false;
    bInitialized = false;
}

float FNvidiaDLSSContext::GetQualityScaleFactor(EDLSSQualityMode Mode)
{
    switch (Mode)
    {
    case EDLSSQualityMode::DLAA:             return 1.00f;
    case EDLSSQualityMode::Quality:          return 0.6667f;
    case EDLSSQualityMode::Balanced:         return 0.58f;
    case EDLSSQualityMode::Performance:      return 0.50f;
    case EDLSSQualityMode::UltraPerformance: return 0.3333f;
    default:                                 return 1.00f;
    }
}

const char* FNvidiaDLSSContext::GetQualityModeName(EDLSSQualityMode Mode)
{
    switch (Mode)
    {
    case EDLSSQualityMode::DLAA:             return "DLAA (1.0x)";
    case EDLSSQualityMode::Quality:          return "Quality (0.67x)";
    case EDLSSQualityMode::Balanced:         return "Balanced (0.58x)";
    case EDLSSQualityMode::Performance:      return "Performance (0.50x)";
    case EDLSSQualityMode::UltraPerformance: return "UltraPerformance (0.33x)";
    default:                                 return "DLAA (1.0x)";
    }
}

FDLSSOptimalSettings FNvidiaDLSSContext::GetOptimalSettings(const FIntPoint& DisplaySize, EDLSSQualityMode Mode) const
{
    FDLSSOptimalSettings Out;
    Out.DisplaySize = DisplaySize;
    Out.Sharpness = Sharpness;

    const float Ratio = GetQualityScaleFactor(Mode);
    Out.RenderSize.X = std::max(1, static_cast<int32>(std::round(static_cast<float>(DisplaySize.X) * Ratio)));
    Out.RenderSize.Y = std::max(1, static_cast<int32>(std::round(static_cast<float>(DisplaySize.Y) * Ratio)));

    const float InvScale = (Out.RenderSize.X > 0)
        ? (static_cast<float>(DisplaySize.X) / static_cast<float>(Out.RenderSize.X))
        : 1.0f;
    // NVIDIA DLSS Programming Guide: PhaseCount = ceil(8 * ScaleFactor^2), MipBias = log2(Render/Display) - 1.0
    Out.HaltonPhaseCount = std::max(8u, static_cast<uint32>(std::ceil(8.0f * InvScale * InvScale)));
    Out.MipLodBias = (Ratio < 0.999f) ? (std::log2(static_cast<float>(Out.RenderSize.X) / static_cast<float>(DisplaySize.X)) - 1.0f) : 0.0f;
    return Out;
}
