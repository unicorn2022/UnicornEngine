#pragma once

#include "RenderPass.h"
#include "Scene.h"
#include "CascadedShadowPass.h"
#include "GPUScene.h"

// ReSTIR GI (Spatiotemporal Reservoir Resampling for Diffuse Global Illumination)
// - Hardware VK_KHR_ray_query path when supported by the GPU
// - Explicit SS-ReSTIR screen-space fallback otherwise
class FReSTIRGIPass final : public FRenderPass
{
public:
    static constexpr uint32 MaxReSTIRPointLights = 64;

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
        bool bRunInternalDenoise = false,
        const FScene* Scene = nullptr,
        const FCascadedShadowData* ShadowData = nullptr,
        const FGPUScene* GPUScene = nullptr,
        bool bFullResolution = false);

    float RayRadiusCm = 420.0f;
    float ThicknessCm = 55.0f;
    uint32 RaySteps = 20;
    uint32 MaxBounces = 4;
    bool IsUsingHardwareRayQuery() const { return bHardwareRayQueryAvailable; }

private:
    bool EnsureHistoryResources(class FDynamicRHI& RHI, uint32 HalfW, uint32 HalfH);

    FRenderPassDesc Desc;
    FRHISamplerRef LinearClampSampler;
    FRHISamplerRef LinearRepeatSampler;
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
    FRHIBufferRef PointLightBuffers[GMaxFramesInFlight];

    FIntPoint CachedHalfSize{ 0, 0 };
    uint32 HistoryReadIdx = 0;
    uint32 FrameSlot = 0;
    uint32 FrameCounter = 0;
    bool bHasHistory = false;
    bool bHistoryInitialized[2]{ false, false };
    bool bHardwareRayQueryAvailable = false;
};
