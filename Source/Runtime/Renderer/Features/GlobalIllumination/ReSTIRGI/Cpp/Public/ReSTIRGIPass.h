#pragma once

#include "RenderPass.h"
#include "Scene.h"
#include "CascadedShadowPass.h"
#include "GPUScene.h"

// ReSTIR GI (Spatiotemporal Reservoir Resampling for Diffuse Global Illumination)
// - Hardware VK_KHR_ray_query path when supported by the GPU
// - Explicit SS-ReSTIR screen-space fallback otherwise
enum class EReSTIRGIResMode : uint32
{
    Auto    = 0, // <=1080P: 1/2 (1/4 px), 2K: 1/3 (1/9 px), 4K: 1/4 (1/16 px); Unified DLRR: <=1080P 1/1, >=2K 1/2
    Half    = 1, // 1/2 per axis (1/4 pixels)
    Third   = 2, // 1/3 per axis (1/9 pixels)
    Quarter = 3, // 1/4 per axis (1/16 pixels)
    Full    = 4  // 1:1 full resolution
};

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
        const FScene* Scene = nullptr,
        const FCascadedShadowData* ShadowData = nullptr,
        const FGPUScene* GPUScene = nullptr,
        bool bFullResolution = false,
        FRHITextureRef PrevSVGFMomentsTex = nullptr,
        FRDGBufferHandle* OutSHARCTableHandle = nullptr,
        FRDGBufferHandle* OutSHARCSH1Handle = nullptr);

    uint32 ResolveTraceDivisor(uint32 FullW, bool bFullResolution) const;
    FIntPoint GetLastTraceSize() const { return CachedHalfSize; }
    uint32 GetLastTraceDivisor() const { return LastTraceDivisor; }

    float RayRadiusCm = 420.0f;
    float ThicknessCm = 55.0f;
    uint32 RaySteps = 20;
    uint32 MaxBounces = 4;
    bool bEnableVarianceGuidedVRS = true;
    bool bEnableSHARCSH1Directional = true;
    EReSTIRGIResMode ResolutionMode = EReSTIRGIResMode::Auto;
    bool IsUsingHardwareRayQuery() const { return bHardwareRayQueryAvailable; }
    FRHIBufferRef GetSHARCTableBuffer() const { return SHARCTableBuffer; }
    FRHIBufferRef GetActiveSHARCUniformBuffer(uint64 InFrameIdx) const { return SHARCUniformBuffers[InFrameIdx % GMaxFramesInFlight]; }

private:
    bool EnsureHistoryResources(class FDynamicRHI& RHI, uint32 HalfW, uint32 HalfH);

    FRenderPassDesc Desc;
    FRHIComputePipelineStateRef SHARCAgeEvictPSO;
    FRHIComputePipelineStateRef SHARCInjectPSO;
    FRHIComputePipelineStateRef SHARCResolvePSO;
    FRHIBufferRef SHARCTableBuffer;
    FRHIBufferRef SHARCAccumBuffer;
    FRHIBufferRef SHARCSH1PayloadBuffer;
    FRHIBufferRef SHARCSH1AccumBuffer;
    FRHIBufferRef SHARCUniformBuffers[GMaxFramesInFlight];
    FRHIBufferRef PrevCameraBuffers[GMaxFramesInFlight];
    FMatrix PrevFrameInvViewProj = FMatrix::Identity();
    float   PrevFrameNearZ = 10.0f;
    uint32  PrevFrameFullW = 1u;
    uint32  PrevFrameFullH = 1u;
    uint32  PrevFrameCounter = 0u;
    FRHISamplerRef LinearClampSampler;
    FRHISamplerRef LinearRepeatSampler;
    FRHISamplerRef NearestClampSampler;

    FRHIComputePipelineStateRef InitialPSO;
    FRHIComputePipelineStateRef TemporalPSO;
    FRHIComputePipelineStateRef SpatialPSO;
    FRHIComputePipelineStateRef ResolvePSO;
    FRHIComputePipelineStateRef UpsamplePSO;

    FRHIBufferRef ReservoirHistory[2];
    FRHIBufferRef InitReservoirBuf;
    FRHIBufferRef TempReservoirBuf;
    FRHIBufferRef RawSHARCReservoirBuf;
    FRHITextureRef DepthNormalHistory[2];
    FRHIBufferRef ViewBuffers[GMaxFramesInFlight];
    FRHIBufferRef PointLightBuffers[GMaxFramesInFlight];

    FIntPoint CachedHalfSize{ 0, 0 };
    uint32 LastTraceDivisor = 2u;
    uint32 HistoryReadIdx = 0;
    uint32 FrameSlot = 0;
    uint32 FrameCounter = 0;
    bool bHasHistory = false;
    bool bPendingSHARCClear = false;
    bool bHistoryInitialized[2]{ false, false };
    bool bHardwareRayQueryAvailable = false;
};
