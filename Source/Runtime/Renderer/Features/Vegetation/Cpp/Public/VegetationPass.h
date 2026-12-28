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
        uint64 FrameIndex);

private:
    static constexpr uint32 MaxClusters = 256;

    bool BuildProceduralFoliage(class FDynamicRHI& RHI);

    FRHIGraphicsPipelineStateRef GBufferPSO;
    FRHIGraphicsPipelineStateRef AssetInstancedPSO;
    FRHISamplerRef LinearRepeatSampler;
    FRHIBufferRef VertexBuffer;
    FRHIBufferRef IndexBuffer;
    FRHIBufferRef DrawMatrixBuffers[GMaxFramesInFlight];
    uint32 IndexCount = 0;
};
