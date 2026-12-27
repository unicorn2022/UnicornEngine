#pragma once

#include "RenderPass.h"
#include "Scene.h"
#include "CascadedShadowPass.h"

class FStandardDeferredLightingPass final : public FRenderPass
{
public:
    FStandardDeferredLightingPass();

    const FRenderPassDesc& GetDesc() const override { return Desc; }
    FPassMemoryFootprint GetMemoryFootprint(const FIntPoint& ViewportSize) const override;

    bool Initialize(class FDynamicRHI& RHI);
    void Shutdown();

    FRDGTextureHandle AddToRDG(
        FRDGBuilder& Builder,
        const FGBufferTargets& GBuffer,
        const FScene& Scene,
        const FSceneView& View,
        const FCascadedShadowData* ShadowData = nullptr,
        bool bSuppressDiffuseIBL = false);

private:
    FRenderPassDesc Desc;
    FRHISamplerRef PointSampler;
    FRHIGraphicsPipelineStateRef DirectionalPSO;
    FRHIGraphicsPipelineStateRef PointLightAdditivePSO;
};
