#pragma once

#include "RenderPass.h"
#include "Scene.h"

// SVGF Spatiotemporal Variance-Guided Filtering Denoiser (Stage: GIDenoiser)
class FSVGFDenoiserPass final : public FRenderPass
{
public:
    FSVGFDenoiserPass();

    const FRenderPassDesc& GetDesc() const override { return Desc; }
    FPassMemoryFootprint GetMemoryFootprint(const FIntPoint& ViewportSize) const override;

    bool Initialize(class FDynamicRHI& RHI);
    void Shutdown();
    void ResetHistoryResources();
    bool HasValidMomentsHistory() const
    {
        return bHasHistory && bHistoryInitialized[HistoryReadIdx] && HistoryMoments[HistoryReadIdx] != nullptr;
    }
    FRHITextureRef GetLatestMomentsTexture() const
    {
        return HasValidMomentsHistory() ? HistoryMoments[HistoryReadIdx] : nullptr;
    }

    FRDGTextureHandle AddToRDG(
        FRDGBuilder& Builder,
        const FGBufferTargets& GBuffer,
        FRDGTextureHandle RawGIIrradiance,
        const FSceneView& View,
        uint64 FrameIndex = 0,
        bool bUseBayerJitter = false);

private:
    bool EnsureHistoryResources(class FDynamicRHI& RHI, uint32 HalfW, uint32 HalfH);

    FRenderPassDesc Desc;
    FRHISamplerRef LinearClampSampler;
    FRHISamplerRef NearestClampSampler;
    FRHIComputePipelineStateRef TemporalPSO;
    FRHIComputePipelineStateRef AtrousPSO;

    FRHITextureRef HistoryRadiance[2];
    FRHITextureRef HistoryMoments[2];
    FRHITextureRef DepthNormalHistory[2];
    FRHIBufferRef ViewBuffers[GMaxFramesInFlight];

    FIntPoint CachedHalfSize{ 0, 0 };
    uint32 HistoryReadIdx = 0;
    bool bHasHistory = false;
    bool bHistoryInitialized[2]{ false, false };
};
