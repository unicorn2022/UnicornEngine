#pragma once

#include "RenderPass.h"
#include "Scene.h"

class FDynamicRHI;

class FSPDBloomPass final : public FRenderPass
{
public:
    FSPDBloomPass();

    const FRenderPassDesc& GetDesc() const override { return Desc; }
    FPassMemoryFootprint GetMemoryFootprint(const FIntPoint& ViewportSize) const override;

    bool Initialize(FDynamicRHI& RHI);
    void Shutdown();

    FRDGTextureHandle AddToRDG(
        FRDGBuilder& Builder,
        FRDGTextureHandle SceneHDR,
        const FSceneView& View,
        FRDGBufferHandle ExposureStateBuf = {},
        float ManualExposure = 1.0f);

    float BloomThreshold = 1.15f;
    float SoftKnee = 0.50f;
    float BloomIntensity = 0.28f;
    float FilterRadius = 1.0f;

private:
    FRenderPassDesc Desc;
    FRHISamplerRef LinearSampler;
    FRHIComputePipelineStateRef SPDDownsamplePSO;
    FRHIComputePipelineStateRef BloomDownsamplePSO;
    FRHIComputePipelineStateRef BloomUpsamplePSO;
};
