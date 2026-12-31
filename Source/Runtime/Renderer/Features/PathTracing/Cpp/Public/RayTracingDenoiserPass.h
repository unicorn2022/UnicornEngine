#pragma once

#include "PathTracingPass.h"

struct FPTAccumState
{
    uint32 FrameCount = 0; // 0/1 = unaccumulated or first frame, >=2 = unbiased accumulated frame count N
    bool bFrozen = false;
    bool bActive = false;
};

// Full-resolution Spatiotemporal Variance-Guided Filtering Denoiser for Pure Ray Tracing
// (Stage: RayTracingDenoiser).
// - When ProgressiveAccumulation is active and stationary (AccumFrameCount >= 2):
//   consumes unbiased mean AccumulatedHDR + single-frame PathTracingHDR to compute
//   VarOfMean = SampleVar / N with synchronized albedo/emissive demodulation and NO
//   secondary fixed-weight temporal EMA, preserving unbiased convergence as N -> inf.
// - When dynamic / unaccumulated (AccumFrameCount <= 1):
//   runs full-res MV temporal reprojection + depth/normal-gated 3x3 variance bootstrapping
//   + statistical 6-sigma firefly suppression + variance-guided A-Trous wavelet filtering.
class FRayTracingSVGFDenoiserPass final : public FRenderPass
{
public:
    FRayTracingSVGFDenoiserPass();

    const FRenderPassDesc& GetDesc() const override { return Desc; }
    FPassMemoryFootprint GetMemoryFootprint(const FIntPoint& ViewportSize) const override;
    void ResetHistoryResources() override;

    bool Initialize(class FDynamicRHI& RHI);
    void Shutdown();

    FRDGTextureHandle AddToRDG(
        FRDGBuilder& Builder,
        FRDGTextureHandle InputHDR,
        FRDGTextureHandle RawHDR,
        const FPathTracingGuides& Guides,
        const FSceneView& View,
        const FPTAccumState& AccumState,
        uint64 FrameIndex);

    uint32 AtrousIterations = 4;    // 0..5 (steps: 1, 2, 4, 8, 16)
    float PhiColor = 2.5f;
    float PhiNormal = 128.0f;
    float PhiDepth = 1.5f;
    float MinPhiLum = 0.04f;
    float RoughnessWeight = 0.15f;
    float MaxHistoryLength = 32.0f;
    bool bEnableTemporal = true;
    bool bDemodulateAlbedo = true;
    bool bFireflySuppression = true;

private:
    bool EnsureHistoryResources(class FDynamicRHI& RHI, uint32 W, uint32 H);

    FRenderPassDesc Desc;
    FRHIComputePipelineStateRef TemporalPSO;
    FRHIComputePipelineStateRef AtrousPSO;

    FRHITextureRef HistoryIllum[2];
    FRHITextureRef HistoryMoments[2];
    FRHITextureRef HistoryNormalDepth[2];
    FRHITextureRef AccumGuideAlbedo;
    FRHITextureRef AccumGuideEmissive;
    FRHIBufferRef UniformBuffers[GMaxFramesInFlight];

    FIntPoint CachedSize{ 0, 0 };
    uint64 LastExecutedFrameIndex = ~0ull;
    uint32 LastAccumFrameCount = 0u;
    uint32 HistoryReadIdx = 0;
    bool bHasHistory = false;
    bool bHistoryInitialized[2]{ false, false };
    bool bAccumGuidesInitialized = false;
    bool bAccumGuidesValid = false;
    bool bPrevDemodulateAlbedo = true;
};

// Native HLSL implementation of the NRD ReBLUR 4-pass denoiser algorithm
// (Stage: RayTracingDenoiser).
// - Pass 1: YCoCg + Normalized HitDistance packing & rotated Poisson PrePass
// - Pass 2: Dual-speed Fast/Slow temporal accumulation with Anti-Lag
// - Pass 3: Multi-stride HistoryFix for newly disoccluded pixels
// - Pass 4: Hit-distance & roughness adaptive rotated Poisson main/post blur
// Supports Primary Surface Replacement (PSR) virtual guides and guarantees zero
// secondary fixed-weight EMA during static progressive accumulation.
class FRayTracingReBLURDenoiserPass final : public FRenderPass
{
public:
    FRayTracingReBLURDenoiserPass();

    const FRenderPassDesc& GetDesc() const override { return Desc; }
    FPassMemoryFootprint GetMemoryFootprint(const FIntPoint& ViewportSize) const override;
    void ResetHistoryResources() override;

    bool Initialize(class FDynamicRHI& RHI);
    void Shutdown();

    FRDGTextureHandle AddToRDG(
        FRDGBuilder& Builder,
        FRDGTextureHandle InputHDR,
        FRDGTextureHandle RawHDR,
        const FPathTracingGuides& Guides,
        const FSceneView& View,
        const FPTAccumState& AccumState,
        uint64 FrameIndex);

    uint32 MaxAccumFrames = 32;
    uint32 MaxFastAccumFrames = 6;
    uint32 HistoryFixFrames = 3;
    float MaxBlurRadius = 18.0f;
    float AntiLagStrength = 0.65f;
    float PlaneDistSensitivity = 0.025f;
    float NormalPower = 32.0f;
    float HitDistScale = 3.0f;
    float RoughnessSensitivity = 0.15f;
    bool bEnableTemporal = true;
    bool bEnablePrePass = true;
    bool bEnableHistoryFix = true;
    bool bDemodulateAlbedo = true;

private:
    bool EnsureHistoryResources(class FDynamicRHI& RHI, uint32 W, uint32 H);

    FRenderPassDesc Desc;
    FRHIComputePipelineStateRef PrePassPSO;
    FRHIComputePipelineStateRef TemporalPSO;
    FRHIComputePipelineStateRef HistoryFixPSO;
    FRHIComputePipelineStateRef BlurPSO;

    FRHITextureRef HistorySlow[2];
    FRHITextureRef HistoryFast[2];
    FRHITextureRef HistoryLen[2];
    FRHITextureRef HistoryNormalDepth[2];
    FRHITextureRef AccumGuideAlbedo;
    FRHITextureRef AccumGuideEmissive;
    FRHIBufferRef UniformBuffers[GMaxFramesInFlight];

    FIntPoint CachedSize{ 0, 0 };
    uint64 LastExecutedFrameIndex = ~0ull;
    uint32 LastAccumFrameCount = 0u;
    uint32 HistoryReadIdx = 0;
    bool bHasHistory = false;
    bool bHistoryInitialized[2]{ false, false };
    bool bAccumGuidesInitialized = false;
    bool bAccumGuidesValid = false;
    bool bPrevDemodulateAlbedo = true;
};
