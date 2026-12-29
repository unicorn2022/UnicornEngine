#pragma once

#include "RenderPass.h"
#include "Scene.h"

class FTranslucencyPass final : public FRenderPass
{
public:
    static constexpr uint32 MaxTranslucentObjects = 128;
    static constexpr uint32 MaxForwardLights = 8;

    FTranslucencyPass();

    const FRenderPassDesc& GetDesc() const override { return Desc; }
    FPassMemoryFootprint GetMemoryFootprint(const FIntPoint& ViewportSize) const override;

    bool Initialize(class FDynamicRHI& RHI);
    void Shutdown();

    void AddToRDG(
        FRDGBuilder& Builder,
        FRDGTextureHandle TargetHDR,
        FRDGTextureHandle SceneDepth,
        const FScene& Scene,
        const FSceneView& View,
        uint64 FrameIndex);

private:
    FRenderPassDesc Desc;
    FRHIGraphicsPipelineStateRef StaticMeshTranslucentPSO;
    FRHISamplerRef LinearRepeatSampler;
    FRHIBufferRef ViewBuffers[GMaxFramesInFlight];
    FRHIBufferRef AssetObjectBuffers[GMaxFramesInFlight];
};
