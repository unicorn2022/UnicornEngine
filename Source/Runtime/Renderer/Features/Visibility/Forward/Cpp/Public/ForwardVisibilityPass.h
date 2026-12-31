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

    FGBufferTargets AddToRDG(FRDGBuilder& Builder, const FScene& Scene, const FSceneView& View, uint64 FrameIndex = 0);

private:
    static constexpr uint32 MaxDrawMatrices = 4096;

    FRenderPassDesc Desc;
    FRHIGraphicsPipelineStateRef BasePassPSO;
    FRHIGraphicsPipelineStateRef DoubleSidedPSO;
    FRHISamplerRef GetMaterialLinearSampler(float MipLodBias);

    FRHISamplerRef LinearRepeatSampler;
    static constexpr uint32 MaxMipBiasSteps = 13;
    FRHISamplerRef BiasedLinearRepeatSamplers[MaxMipBiasSteps];
    FRHIBufferRef DrawMatrixBuffers[GMaxFramesInFlight];
};
