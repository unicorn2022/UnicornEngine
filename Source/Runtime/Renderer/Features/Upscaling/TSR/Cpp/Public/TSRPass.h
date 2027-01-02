#pragma once

#include "RenderPass.h"
#include "Scene.h"

class FDynamicRHI;

class FTSRPass final : public FRenderPass
{
public:
    FTSRPass();

    const FRenderPassDesc& GetDesc() const override { return Desc; }
    FPassMemoryFootprint GetMemoryFootprint(const FIntPoint& ViewportSize) const override;
    void ResetHistoryResources() override;

    bool Initialize(FDynamicRHI& RHI);
    void Shutdown();

    FRDGTextureHandle AddToRDG(
        FRDGBuilder& Builder,
        FRDGTextureHandle InputSceneHDR,
        FRDGTextureHandle SceneDepth,
        FRDGTextureHandle MotionVector,
        const FSceneView& View,
        const FIntPoint& OutputSize,
        FRDGTextureHandle ReactiveMask = {},
        uint64 FrameIndex = 0);

    float RenderScale = 1.0f;

private:
    void EnsureHistory(FDynamicRHI& RHI, uint32 OutW, uint32 OutH);

    FRenderPassDesc Desc;
    FRHISamplerRef LinearClampSampler;
    FRHIComputePipelineStateRef DilateAndGuidePSO;
    FRHIComputePipelineStateRef HistoryUpscalePSO;

    FRHIBufferRef UniformBuffers[GMaxFramesInFlight];
    FRHITextureRef ColorHistoryTextures[2];
    FRHITextureRef CompactLinearAlphaHistory[2]; // R8_UNORM (UE 5.9 37%+ VRAM reduction!)
    uint32 CachedOutW = 0;
    uint32 CachedOutH = 0;
    bool bHistoryValid = false;
    bool bSlotInitialized[2]{ false, false };
};
