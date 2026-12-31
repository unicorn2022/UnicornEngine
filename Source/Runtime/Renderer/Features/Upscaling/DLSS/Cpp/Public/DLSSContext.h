#pragma once

#include "CoreMinimal.h"
#include "DynamicRHI.h"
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

struct FDLSSSuperResEvalDesc
{
    FRHITextureRef   ColorInput;
    FRHITextureRef   ColorOutput;
    FRHITextureRef   Depth;
    FRHITextureRef   MotionVectors;
    FIntPoint        RenderSize{ 1280, 720 };
    FIntPoint        OutputSize{ 1280, 720 };
    FVector2D        JitterOffsetPx{ 0.0f, 0.0f };
    FVector2D        MVScale{ 1.0f, 1.0f };
    float            Sharpness = 0.0f;
    bool             bReset    = false;
    EDLSSQualityMode Quality   = EDLSSQualityMode::Quality;
};

struct FDLSSRayReconEvalDesc
{
    FRHITextureRef   ColorInput;
    FRHITextureRef   ColorOutput;
    FRHITextureRef   DiffuseAlbedo;
    FRHITextureRef   SpecularAlbedo;
    FRHITextureRef   NormalRoughness; // xyz = world normal, w = linear roughness
    FRHITextureRef   LinearDepth;     // R32_SFLOAT linear positive depth
    FRHITextureRef   SpecHitDist;     // R32_SFLOAT specular hit distance
    FRHITextureRef   MotionVectors;
    FIntPoint        RenderSize{ 1280, 720 };
    FIntPoint        OutputSize{ 1280, 720 };
    FVector2D        JitterOffsetPx{ 0.0f, 0.0f };
    FVector2D        MVScale{ 1.0f, 1.0f };
    FMatrix          WorldToView = FMatrix::Identity();
    FMatrix          ViewToClip  = FMatrix::Identity();
    float            FrameTimeDeltaMs = 16.67f;
    bool             bReset           = false;
    EDLSSQualityMode Quality          = EDLSSQualityMode::DLAA;
};

// Unified NVIDIA NGX SDK context supporting both DLSS-SR (Super Resolution / DLAA)
// and DLSS-RR / DLRR (Ray Reconstruction). Falls back cleanly when UNICORN_ENABLE_DLSS=0
// or when running on non-RTX / Android / Web platforms.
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
    FDLSSOptimalSettings GetOptimalRayReconSettings(const FIntPoint& DisplaySize, EDLSSQualityMode Mode) const;

    bool EvaluateSuperResolution(void* VkCmdBuf, const FDLSSSuperResEvalDesc& Desc);
    bool EvaluateRayReconstruction(void* VkCmdBuf, const FDLSSRayReconEvalDesc& Desc);
    void ReleaseFeatureHandles();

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
