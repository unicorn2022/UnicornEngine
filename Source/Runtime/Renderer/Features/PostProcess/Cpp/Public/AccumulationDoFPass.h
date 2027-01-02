#pragma once

#include "RenderPass.h"
#include "Scene.h"

class FDynamicRHI;

class FAccumulationDoFPass final : public FRenderPass
{
public:
    FAccumulationDoFPass();

    const FRenderPassDesc& GetDesc() const override { return Desc; }
    FPassMemoryFootprint GetMemoryFootprint(const FIntPoint& ViewportSize) const override;

    bool Initialize(FDynamicRHI& RHI);
    void Shutdown();

    FRDGTextureHandle AddToRDG(
        FRDGBuilder& Builder,
        FRDGTextureHandle SceneHDR,
        FRDGTextureHandle SceneDepth,
        const FSceneView& View);

    float FocusDistanceCm = 350.0f;
    float MaxCoCRadiusPx = 12.0f;
    float ApertureScale = 0.0f;

private:
    FRenderPassDesc Desc;
    FRHISamplerRef LinearSampler;
    FRHISamplerRef NearestSampler;
    FRHIComputePipelineStateRef TileFlattenPSO;
    FRHIComputePipelineStateRef TileDilatePSO;
    FRHIComputePipelineStateRef GatherDoFPSO;
};
