#pragma once

#include "RenderPass.h"
#include "Scene.h"

class FToneMappingPass final : public FRenderPass
{
public:
    FToneMappingPass();

    const FRenderPassDesc& GetDesc() const override { return Desc; }
    FPassMemoryFootprint GetMemoryFootprint(const FIntPoint& ViewportSize) const override;

    bool Initialize(class FDynamicRHI& RHI, EPixelFormat OutputFormat);
    void Shutdown();

    void AddToRDG(
        FRDGBuilder& Builder,
        FRDGTextureHandle SceneColorHDR,
        FRDGTextureHandle OutputTarget,
        const FSceneView& View,
        FRDGTextureHandle ExternalBloomHDR = {},
        FRDGBufferHandle ExposureStateBuffer = {},
        bool bExternalBloomControlled = false,
        float ExternalBloomIntensity = -1.0f);

    float Exposure = 1.25f;
    bool bEnableBloom = true;
    float BloomThreshold = 1.15f;
    float BloomIntensity = 0.28f;

private:
    FRenderPassDesc Desc;
    FRHISamplerRef LinearSampler;
    FRHIGraphicsPipelineStateRef ToneMapPSO;
    FRHIComputePipelineStateRef BloomExtractPSO;
    FRHIComputePipelineStateRef BloomDownsamplePSO;
    FRHIComputePipelineStateRef BloomUpsamplePSO;
};
