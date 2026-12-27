#pragma once

#include "RenderPass.h"
#include "Scene.h"

class FParticleAndBillboardPass final : public FRenderPass
{
public:
    static constexpr uint32 MaxParticles = 2048;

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

    uint32 ActiveParticleCount = 1024;
    float EmissionScale = 1.8f;
    float ParticleSizeScale = 1.0f;
    float SimulationSpeed = 1.0f;
    float SoftFadeCm = 35.0f;

private:
    FRenderPassDesc Desc;
    FRHISamplerRef NearestSampler;
    FRHIComputePipelineStateRef SimPSO;
    FRHIGraphicsPipelineStateRef BillboardPSO;
    FRHIBufferRef ParticleBuffer;
    FRHIBufferRef UniformBuffers[GMaxFramesInFlight];
    bool bParticlesInitialized = false;
    float LastTimeSeconds = 0.0f;
};
