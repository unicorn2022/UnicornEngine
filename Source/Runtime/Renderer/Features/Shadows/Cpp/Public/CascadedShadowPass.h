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

struct FPointShadowTileAlloc
{
    uint32 LightIndex = 0;
    uint32 Slot = 0;
    uint32 TileSizePx = 128; // 512, 256, or 128
    uint32 FaceX[6]{};
    uint32 FaceY[6]{};
};

class FCascadedShadowPass final : public FRenderPass
{
public:
    static constexpr uint32 AtlasResolution = 4096;
    static constexpr uint32 CascadeCount = 4;
    static constexpr uint32 MaxPointShadowLights = 8;
    static constexpr uint32 LocalAtlasResolution = 2048;
    static constexpr uint32 LocalAtlasBaseCell = 128; // 16x16 grid of 128px base cells

    // Distance/radius priority dynamic tile allocator (512^2 / 256^2 / 128^2 per cube face)
    static TArray<FPointShadowTileAlloc> AllocatePointShadowAtlasTiles(
        const TArray<FPointLightData>& PointLights,
        const FVector& CameraPos,
        uint32 MaxLights = MaxPointShadowLights);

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
