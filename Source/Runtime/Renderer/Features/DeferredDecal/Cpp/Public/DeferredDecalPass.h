#pragma once

#include "RenderPass.h"
#include "Scene.h"

class FDeferredDecalPass final : public FRenderPass
{
public:
    static constexpr uint32 MaxDecals = 64;

    FDeferredDecalPass();

    const FRenderPassDesc& GetDesc() const override { return Desc; }
    FPassMemoryFootprint GetMemoryFootprint(const FIntPoint& ViewportSize) const override;

    bool Initialize(class FDynamicRHI& RHI);
    void Shutdown();

    void AddToRDG(
        FRDGBuilder& Builder,
        const FGBufferTargets& GBuffer,
        const FScene& Scene,
        const FSceneView& View,
        uint64 FrameIndex);

private:
    FRenderPassDesc Desc;
    FRHISamplerRef NearestSampler;
    FRHISamplerRef LinearClampSampler;
    FRHIComputePipelineStateRef DecalPSO;
    FRHIBufferRef ViewBuffers[GMaxFramesInFlight];
    FRHIBufferRef DecalBuffers[GMaxFramesInFlight];
};
