#pragma once

#include "RenderPass.h"
#include "Scene.h"

struct FCascadedShadowData
{
    FRDGTextureHandle ShadowAtlas;
    FRHIBufferRef ShadowDataBuffer;
};

class FCascadedShadowPass final : public FRenderPass
{
public:
    static constexpr uint32 AtlasResolution = 4096;
    static constexpr uint32 CascadeCount = 4;

    FCascadedShadowPass();

    const FRenderPassDesc& GetDesc() const override { return Desc; }
    FPassMemoryFootprint GetMemoryFootprint(const FIntPoint& ViewportSize) const override;

    bool Initialize(class FDynamicRHI& RHI);
    void Shutdown();

    FCascadedShadowData AddToRDG(FRDGBuilder& Builder, const FScene& Scene, const FSceneView& View, uint64 FrameIndex = 0);

private:
    FRenderPassDesc Desc;
    FRHIGraphicsPipelineStateRef DepthPSO;
    FRHIBufferRef ShadowDataBuffers[GMaxFramesInFlight];
    FRHISamplerRef NearestClampSampler;
    uint32 FrameSlot = 0;
};
