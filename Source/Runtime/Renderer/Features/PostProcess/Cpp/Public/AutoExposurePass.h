#pragma once

#include "RenderPass.h"
#include "Scene.h"
#include "UE59ExtendedGpuTypes.h"
#include <mutex>

class FDynamicRHI;

class FAutoExposurePass final : public FRenderPass
{
public:
    FAutoExposurePass();

    const FRenderPassDesc& GetDesc() const override { return Desc; }
    FPassMemoryFootprint GetMemoryFootprint(const FIntPoint& ViewportSize) const override;
    void ResetHistoryResources() override;

    bool Initialize(FDynamicRHI& RHI);
    void Shutdown();

    FRDGBufferHandle AddToRDG(
        FRDGBuilder& Builder,
        FRDGTextureHandle SceneHDR,
        const FSceneView& View,
        uint64 FrameIndex,
        ERHIQueueType QueueType = ERHIQueueType::AsyncCompute);

    // Reads the latest completed frame's GPU auto-exposure state without stalling.
    bool GetLastReadbackState(FAutoExposureStateGPU& OutState) const;

    float KeyValueEV = 0.16f;
    float LowPercentile = 0.40f;
    float HighPercentile = 0.90f;
    float MinLogLum = -8.0f;
    float MaxLogLum = 8.0f;
    float AdaptationSpeedUp = 3.0f;
    float AdaptationSpeedDown = 1.5f;
    float MinExposure = 0.45f;
    float MaxExposure = 2.00f;

private:
    FRenderPassDesc Desc;
    FRHIComputePipelineStateRef BuildHistogramPSO;
    FRHIComputePipelineStateRef AdaptExposurePSO;
    FRHIBufferRef HistogramBuffer;
    FRHIBufferRef ExposureStateBuffer;
    FRHIBufferRef ReadbackBuffers[GMaxFramesInFlight];
    mutable std::mutex ReadbackMutex;
    bool bReadbackValid[GMaxFramesInFlight]{ false, false };
    uint32 LastWrittenReadbackSlot = 0;
    bool bHistogramInitialized = false;
    bool bExposureStateInitialized = false;
    bool bPendingReset = true;
};
