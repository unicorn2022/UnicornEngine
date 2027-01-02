#pragma once

#include "RenderPass.h"
#include "Scene.h"

class FVegetationPass
{
public:
    bool Initialize(class FDynamicRHI& RHI);
    void Shutdown();

    void AddToRDG(
        FRDGBuilder& Builder,
        const FGBufferTargets& GBuffer,
        const FScene& Scene,
        const FSceneView& View,
        uint64 FrameIndex,
        FRDGBufferHandle WindSpringBuf = {});

private:
    static constexpr uint32 MaxClusters = 256;

    FRHIGraphicsPipelineStateRef AssetInstancedPSO;
    FRHISamplerRef LinearRepeatSampler;
    FRHIBufferRef DrawMatrixBuffers[GMaxFramesInFlight];
};
