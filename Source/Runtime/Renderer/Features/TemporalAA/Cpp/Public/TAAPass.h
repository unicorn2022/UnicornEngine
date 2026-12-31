#pragma once

#include "RenderPass.h"
#include "Scene.h"

class FTAAPass final : public FRenderPass
{
public:
    FTAAPass();

    const FRenderPassDesc& GetDesc() const override { return Desc; }
    FPassMemoryFootprint GetMemoryFootprint(const FIntPoint& ViewportSize) const override;

    bool Initialize(class FDynamicRHI& RHI);
    void Shutdown();
    void ResetHistoryResources();

    FRDGTextureHandle AddToRDG(
        FRDGBuilder& Builder,
        FRDGTextureHandle InputHDR,
        const FGBufferTargets& GBuffer,
        const FSceneView& View,
        uint64 FrameIndex = 0,
        const FIntPoint* OptionalDisplaySize = nullptr);

    float HistoryWeight = 0.90f; // Temporal blend weight for valid history
    float Sharpness     = 0.25f; // RCAS sharpening strength (0 = off)

private:
    void EnsureHistoryResources(class FDynamicRHI& RHI, uint32 W, uint32 H);

    FRenderPassDesc Desc;
    FRHISamplerRef LinearClampSampler;
    FRHISamplerRef NearestClampSampler;
    FRHIComputePipelineStateRef ResolvePSO;
    FRHIComputePipelineStateRef SharpenPSO;
    FRHIBufferRef ViewBuffers[GMaxFramesInFlight];
    FRHITextureRef HistoryTextures[2];
    bool bHistoryValid[2]{ false, false };
    uint32 HistoryIdx = 0;
    FIntPoint CachedSize{ 0, 0 };
};
