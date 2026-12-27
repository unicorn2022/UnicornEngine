#pragma once

#include "RenderPass.h"
#include "Scene.h"

class FForwardVisibilityPass final : public FRenderPass
{
public:
    FForwardVisibilityPass();

    const FRenderPassDesc& GetDesc() const override { return Desc; }
    FPassMemoryFootprint GetMemoryFootprint(const FIntPoint& ViewportSize) const override;

    bool Initialize(class FDynamicRHI& RHI);
    void Shutdown();

    FGBufferTargets AddToRDG(FRDGBuilder& Builder, const FScene& Scene, const FSceneView& View);

private:
    FRenderPassDesc Desc;
    FRHIGraphicsPipelineStateRef BasePassPSO;
    FRHISamplerRef LinearRepeatSampler;
};
