#pragma once

#include "RenderPass.h"
#include "Scene.h"

// Pure Spatial Joint Bilateral Filter Denoiser (zero temporal history, Stage: GIDenoiser)
class FBilateralDenoiserPass final : public FRenderPass
{
public:
    FBilateralDenoiserPass();

    const FRenderPassDesc& GetDesc() const override { return Desc; }
    FPassMemoryFootprint GetMemoryFootprint(const FIntPoint& ViewportSize) const override;

    bool Initialize(class FDynamicRHI& RHI);
    void Shutdown();

    FRDGTextureHandle AddToRDG(
        FRDGBuilder& Builder,
        const FGBufferTargets& GBuffer,
        FRDGTextureHandle RawGIIrradiance,
        const FSceneView& View,
        uint64 FrameIndex = 0,
        bool bUseBayerJitter = false);

private:
    FRenderPassDesc Desc;
    FRHISamplerRef NearestClampSampler;
    FRHIComputePipelineStateRef FilterPSO;
    FRHIBufferRef ViewBuffers[GMaxFramesInFlight];
};
