#pragma once

#include "RenderPass.h"
#include "Scene.h"

// Screen-Space ReSTIR GI (Spatiotemporal Reservoir Resampling for Diffuse Global Illumination)
class FReSTIRGIPass final : public FRenderPass
{
public:
    FReSTIRGIPass();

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

    float RayRadiusCm = 420.0f;
    float ThicknessCm = 55.0f;
    uint32 RaySteps = 20;

private:
    bool EnsureHistoryResources(class FDynamicRHI& RHI, uint32 HalfW, uint32 HalfH);

    FRenderPassDesc Desc;
    FRHISamplerRef LinearClampSampler;
    FRHISamplerRef NearestClampSampler;

    FRHIComputePipelineStateRef InitialPSO;
    FRHIComputePipelineStateRef TemporalPSO;
    FRHIComputePipelineStateRef SpatialPSO;
    FRHIComputePipelineStateRef ResolvePSO;
    FRHIComputePipelineStateRef DenoisePSO;

    FRHIBufferRef ReservoirHistory[2];
    FRHIBufferRef InitReservoirBuf;
    FRHIBufferRef TempReservoirBuf;
    FRHITextureRef DepthNormalHistory[2];
    FRHITextureRef FinalHistory[2];
    FRHIBufferRef ViewBuffers[GMaxFramesInFlight];

    FIntPoint CachedHalfSize{ 0, 0 };
    uint32 HistoryReadIdx = 0;
    uint32 FrameSlot = 0;
    uint32 FrameCounter = 0;
    bool bHasHistory = false;
    bool bHistoryInitialized[2]{ false, false };
};
