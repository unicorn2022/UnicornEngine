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

    FRDGTextureHandle AddToRDG(
        FRDGBuilder& Builder,
        const FGBufferTargets& GBuffer,
        FRDGTextureHandle HiZHandle,
        FRDGTextureHandle PrevSceneColorHDR,
        const FSceneView& View,
        uint64 FrameIndex = 0);

    float RayRadiusCm = 280.0f;
    float ThicknessCm = 45.0f;
    uint32 RaySteps = 16;
    uint32 MaxBounces = 4;

private:
    void CreateBlueNoiseLUT(class FDynamicRHI& RHI);

    FRenderPassDesc Desc;
    FRHISamplerRef LinearClampSampler;
    FRHISamplerRef NearestClampSampler;
    FRHIComputePipelineStateRef RayMarchPSO;

    FRHITextureRef BlueNoiseLUT;
    FRHIBufferRef ViewBuffers[GMaxFramesInFlight];

    uint32 FrameSlot = 0;
    uint32 FrameCounter = 0;
};
