#pragma once

#include "CoreMinimal.h"
#include "Math/UnicornMath.h"

enum class EDLSSQualityMode : uint8
{
    DLAA             = 0, // 1.00x
    Quality          = 1, // 0.67x
    Balanced         = 2, // 0.58x
    Performance      = 3, // 0.50x
    UltraPerformance = 4  // 0.33x
};

struct FDLSSOptimalSettings
{
    FIntPoint RenderSize{ 1280, 720 };
    FIntPoint DisplaySize{ 1280, 720 };
    float     Sharpness        = 0.0f;
    float     MipLodBias       = 0.0f;
    uint32    HaltonPhaseCount = 8;
};

// Unified NVIDIA NGX SDK context supporting both DLSS-SR (Super Resolution / DLAA)
// and DLSS-RR / DLRR (Ray Reconstruction). Compiles as a zero-dependency Stub when
// UNICORN_ENABLE_DLSS=0 or when running on non-RTX / Android / Web platforms.
class FNvidiaDLSSContext
{
public:
    static FNvidiaDLSSContext& Get();

    bool Initialize(class FDynamicRHI& RHI);
    void Shutdown();

    bool IsSuperResAvailable() const { return bDLSSSuperResAvailable; }
    bool IsRayReconAvailable() const { return bDLSSRayReconAvailable; }
    bool IsInitialized() const { return bInitialized; }

    EDLSSQualityMode GetQualityMode() const { return QualityMode; }
    void SetQualityMode(EDLSSQualityMode Mode) { QualityMode = Mode; }

    float GetSharpness() const { return Sharpness; }
    void SetSharpness(float InSharpness) { Sharpness = std::clamp(InSharpness, 0.0f, 1.0f); }

    bool GetAutoExposure() const { return bAutoExposure; }
    void SetAutoExposure(bool bEnable) { bAutoExposure = bEnable; }

    void RequestHistoryReset() { bPendingReset = true; }
    bool ConsumeHistoryReset()
    {
        const bool R = bPendingReset;
        bPendingReset = false;
        return R;
    }

    FDLSSOptimalSettings GetOptimalSettings(const FIntPoint& DisplaySize, EDLSSQualityMode Mode) const;
    static const char* GetQualityModeName(EDLSSQualityMode Mode);
    static float GetQualityScaleFactor(EDLSSQualityMode Mode);

private:
    FNvidiaDLSSContext() = default;

    bool bInitialized = false;
    bool bDLSSSuperResAvailable = false;
    bool bDLSSRayReconAvailable = false;
    EDLSSQualityMode QualityMode = EDLSSQualityMode::Quality;
    float Sharpness = 0.0f;
    bool bAutoExposure = true;
    bool bPendingReset = false;
};
