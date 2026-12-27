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

    void AddToRDG(FRDGBuilder& Builder, FRDGTextureHandle SceneColorHDR, FRDGTextureHandle OutputTarget, const FSceneView& View);

    float Exposure = 1.25f;

private:
    FRenderPassDesc Desc;
    FRHISamplerRef LinearSampler;
    FRHIGraphicsPipelineStateRef ToneMapPSO;
};
