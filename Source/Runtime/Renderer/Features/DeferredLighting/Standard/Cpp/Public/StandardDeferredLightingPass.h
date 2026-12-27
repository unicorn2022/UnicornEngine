#pragma once

#include "RenderPass.h"
#include "Scene.h"

class FStandardDeferredLightingPass final : public FRenderPass
{
public:
    FStandardDeferredLightingPass();

    const FRenderPassDesc& GetDesc() const override { return Desc; }
    FPassMemoryFootprint GetMemoryFootprint(const FIntPoint& ViewportSize) const override;

    bool Initialize(class FDynamicRHI& RHI);
    void Shutdown();

    FRDGTextureHandle AddToRDG(FRDGBuilder& Builder, const FGBufferTargets& GBuffer, const FScene& Scene, const FSceneView& View);

private:
    FRenderPassDesc Desc;
    FRHISamplerRef PointSampler;
    FRHIGraphicsPipelineStateRef DirectionalPSO;
    FRHIGraphicsPipelineStateRef PointLightAdditivePSO;
};
