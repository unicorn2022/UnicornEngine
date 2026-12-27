#pragma once

#include "RenderPass.h"
#include "Scene.h"
#include "CascadedShadowPass.h"

class FClusteredDeferredLightingPass final : public FRenderPass
{
public:
    static constexpr uint32 GridSizeX = 16;
    static constexpr uint32 GridSizeY = 9;
    static constexpr uint32 GridSizeZ = 24;
    static constexpr uint32 TotalClusters = GridSizeX * GridSizeY * GridSizeZ; // 3,456
    static constexpr uint32 MaxPointLights = 1024;
    static constexpr uint32 MaxLightsPerCluster = 64;
    static constexpr uint32 MaxTotalLightIndices = TotalClusters * MaxLightsPerCluster;

    FClusteredDeferredLightingPass();

    const FRenderPassDesc& GetDesc() const override { return Desc; }
    FPassMemoryFootprint GetMemoryFootprint(const FIntPoint& ViewportSize) const override;

    bool Initialize(class FDynamicRHI& RHI);
    void Shutdown();

    FRDGTextureHandle AddToRDG(
        FRDGBuilder& Builder,
        const FGBufferTargets& GBuffer,
        const FScene& Scene,
        const FSceneView& View,
        const FCascadedShadowData* ShadowData = nullptr);

private:
    FRenderPassDesc Desc;
    FRHISamplerRef PointSampler;
    FRHIComputePipelineStateRef BuildAABBPSO;
    FRHIComputePipelineStateRef LightCullPSO;
    FRHIComputePipelineStateRef ShadePSO;

    // Persistent cluster buffers
    FRHIBufferRef ClusterAABBBuffer;
    FRHIBufferRef LightGridBuffer;
    FRHIBufferRef LightIndexListBuffer;
    FRHIBufferRef LightIndexCounterBuffer;

    // Ring-buffered per-frame CPU-written uniform/light buffers
    FRHIBufferRef ClusterViewBuffers[GMaxFramesInFlight];
    FRHIBufferRef PointLightBuffers[GMaxFramesInFlight];
    uint32 FrameSlot = 0;
};
