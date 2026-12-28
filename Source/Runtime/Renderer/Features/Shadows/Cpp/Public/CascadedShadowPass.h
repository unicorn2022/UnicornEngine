#pragma once

#include "RenderPass.h"
#include "Scene.h"

struct FCascadedShadowData
{
    FRDGTextureHandle ShadowAtlas;
    FRDGTextureHandle LocalShadowAtlas;
    FRHIBufferRef ShadowDataBuffer;
    TArray<int32> PointLightShadowSlots;

    int32 GetPointShadowSlot(uint32 LightIdx) const
    {
        return (LightIdx < PointLightShadowSlots.size()) ? PointLightShadowSlots[LightIdx] : -1;
    }
};

class FCascadedShadowPass final : public FRenderPass
{
public:
    static constexpr uint32 AtlasResolution = 4096;
    static constexpr uint32 CascadeCount = 4;
    static constexpr uint32 MaxPointShadowLights = 8;
    static constexpr uint32 LocalAtlasResolution = 2048;
    static constexpr uint32 LocalAtlasGrid = 8; // 8x8 = 64 tiles of 256x256 (holds 8x6=48 faces)

    FCascadedShadowPass();

    const FRenderPassDesc& GetDesc() const override { return Desc; }
    FPassMemoryFootprint GetMemoryFootprint(const FIntPoint& ViewportSize) const override;

    bool Initialize(class FDynamicRHI& RHI);
    void Shutdown();

    FCascadedShadowData AddToRDG(
        FRDGBuilder& Builder,
        const FScene& Scene,
        const FSceneView& View,
        uint64 FrameIndex = 0,
        const TArray<struct FSkinnedShadowDrawItem>* SkinnedShadowItems = nullptr);

private:
    FRenderPassDesc Desc;
    FRHIGraphicsPipelineStateRef DepthPSO;
    FRHIBufferRef ShadowDataBuffers[GMaxFramesInFlight];
    FRHISamplerRef NearestClampSampler;
    FRHISamplerRef LinearWrapSampler;
    uint32 FrameSlot = 0;
};
