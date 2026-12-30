#pragma once

#include "RenderPass.h"
#include "Scene.h"

class FParticleAndBillboardPass final : public FRenderPass
{
public:
    static constexpr uint32 MaxParticles  = 16384;
    static constexpr uint32 MaxEmitters   = 32;
    static constexpr uint32 MaxBillboards = 512;

    FParticleAndBillboardPass();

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
    FRHISamplerRef NearestSampler;
    FRHIComputePipelineStateRef SimPSO;
    FRHIGraphicsPipelineStateRef BillboardPSO;
    FRHIGraphicsPipelineStateRef StandaloneBillboardPSO;
    FRHIBufferRef ParticleBuffer;
    FRHIBufferRef UniformBuffers[GMaxFramesInFlight];
    FRHIBufferRef EmitterBuffers[GMaxFramesInFlight];
    FRHIBufferRef BillboardBuffers[GMaxFramesInFlight];
    bool bParticlesInitialized = false;
    float LastTimeSeconds = 0.0f;
};
