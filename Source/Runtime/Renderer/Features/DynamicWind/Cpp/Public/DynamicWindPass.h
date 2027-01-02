#pragma once

#include "RenderPass.h"
#include "Scene.h"

class FDynamicRHI;

class FDynamicWindPass final : public FRenderPass
{
public:
    static constexpr uint32 DefaultSpringCapacity = 4096;

    FDynamicWindPass();

    const FRenderPassDesc& GetDesc() const override { return Desc; }
    FPassMemoryFootprint GetMemoryFootprint(const FIntPoint& ViewportSize) const override;
    void ResetHistoryResources() override;

    bool Initialize(FDynamicRHI& RHI);
    void Shutdown();

    FRDGBufferHandle AddToRDG(
        FRDGBuilder& Builder,
        const FScene& Scene,
        float TimeSec,
        float DeltaTimeSec,
        uint64 FrameIndex = 0,
        ERHIQueueType QueueType = ERHIQueueType::AsyncCompute);

    FRHIBufferRef GetCurrentSpringBuffer(uint64 FrameIndex) const
    {
        return SpringStateBuffers[FrameIndex & 1ull];
    }

    FVector WindDirection = FVector(0.8f, 0.4f, 0.05f);
    float   WindSpeed     = 4.5f;
    float   GustFrequency = 2.2f;
    float   DampingRatio  = 0.28f;
    float   NaturalOmega  = 7.5f;

private:
    FRenderPassDesc Desc;
    FRHIComputePipelineStateRef IntegrateWindPSO;
    FRHIBufferRef WindFieldBuffers[GMaxFramesInFlight];
    FRHIBufferRef SpringStateBuffers[2];
    bool bInitializedSprings = false;
};
