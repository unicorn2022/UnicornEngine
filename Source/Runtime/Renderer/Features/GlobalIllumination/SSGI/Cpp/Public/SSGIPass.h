#pragma once

#include "RenderPass.h"
#include "Scene.h"

class FSSGIPass final : public FRenderPass
{
public:
    FSSGIPass();

    const FRenderPassDesc& GetDesc() const override { return Desc; }
    FPassMemoryFootprint GetMemoryFootprint(const FIntPoint& ViewportSize) const override;

    bool Initialize(class FDynamicRHI& RHI);
    void Shutdown();
    void ResetHistoryResources();

    FRDGTextureHandle AddToRDG(
        FRDGBuilder& Builder,
        const FGBufferTargets& GBuffer,
        FRDGTextureHandle HiZHandle,
        FRDGTextureHandle PrevSceneColorHDR,
        const FSceneView& View,
        uint64 FrameIndex = 0,
        bool bRunInternalDenoise = false);

    float RayRadiusCm = 280.0f;
    float ThicknessCm = 45.0f;
    uint32 RaySteps = 16;
    uint32 MaxBounces = 4;

private:
    bool EnsureHistoryResources(class FDynamicRHI& RHI, uint32 HalfW, uint32 HalfH);
    void CreateBlueNoiseLUT(class FDynamicRHI& RHI);

    FRenderPassDesc Desc;
    FRHISamplerRef LinearClampSampler;
    FRHISamplerRef NearestClampSampler;
    FRHIComputePipelineStateRef RayMarchPSO;
    FRHIComputePipelineStateRef TemporalPSO;
    FRHIComputePipelineStateRef SpatialDenoisePSO;

    FRHITextureRef BlueNoiseLUT;
    FRHITextureRef HistoryRadiance[2];
    FRHITextureRef HistoryMoments[2];
    FRHITextureRef DepthNormalHistory[2];
    FRHIBufferRef ViewBuffers[GMaxFramesInFlight];

    FIntPoint CachedHalfSize{ 0, 0 };
    uint32 HistoryReadIdx = 0;
    uint32 FrameSlot = 0;
    uint32 FrameCounter = 0;
    bool bHasHistory = false;
    bool bHistoryInitialized[2]{ false, false };
};
