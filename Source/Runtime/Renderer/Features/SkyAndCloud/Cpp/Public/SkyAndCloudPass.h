#pragma once

#include "RenderPass.h"
#include "Scene.h"

class FSkyAndCloudPass final : public FRenderPass
{
public:
    FSkyAndCloudPass();

    const FRenderPassDesc& GetDesc() const override { return Desc; }
    FPassMemoryFootprint GetMemoryFootprint(const FIntPoint& ViewportSize) const override;

    bool Initialize(class FDynamicRHI& RHI);
    void Shutdown();

    FRDGTextureHandle AddToRDG(
        FRDGBuilder& Builder,
        FRDGTextureHandle InputHDR,
        FRDGTextureHandle SceneDepth,
        const FScene& Scene,
        const FSceneView& View,
        uint64 FrameIndex);

    float CloudCoverage = 0.48f;
    float CloudDensity = 0.85f;
    float WindSpeed = 1.0f;
    float AerialFogDensity = 0.000045f;

private:
    FRenderPassDesc Desc;
    FRHIComputePipelineStateRef TransmittanceLUTPSO;
    FRHIComputePipelineStateRef SkyViewLUTPSO;
    FRHISamplerRef NearestSampler;
    FRHIComputePipelineStateRef SkyCloudPSO;
    FRHIBufferRef UniformBuffers[GMaxFramesInFlight];
};
