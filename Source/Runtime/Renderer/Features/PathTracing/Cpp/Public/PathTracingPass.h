#pragma once

#include "RenderPass.h"
#include "Scene.h"
#include "GPUScene.h"

struct FPathTracingGuides
{
    FRDGTextureHandle AlbedoRoughness; // Full-res RGBA16F: rgb = DemodAlbedo, a = Roughness
    FRDGTextureHandle NormalDepth;     // Full-res RGBA32F: x = LinearDepth (cm, 0=sky), yzw = WorldNormal
    FRDGTextureHandle Emissive;        // Full-res RGBA16F: rgb = PrimaryHit/PSR Emissive, a = First-bounce Indirect HitDistance (cm, 0=sky/miss)
    FRDGTextureHandle MotionVector;    // Full-res RG16F:   xy = CurrUV - PrevUV (unjittered)
};

class FUnbiasedPathTracerPass final : public FRenderPass
{
public:
    static constexpr uint32 MaxPTPointLights = 64;

    FUnbiasedPathTracerPass();

    const FRenderPassDesc& GetDesc() const override { return Desc; }
    FPassMemoryFootprint GetMemoryFootprint(const FIntPoint& ViewportSize) const override;

    bool Initialize(class FDynamicRHI& RHI);
    void Shutdown();

    bool IsHardwareRayQueryAvailable() const { return bHardwareRayQueryAvailable; }

    FRDGTextureHandle AddToRDG(
        FRDGBuilder& Builder,
        const FScene& Scene,
        const FGPUScene& GPUScene,
        const FSceneView& View,
        uint64 FrameIndex,
        bool bDirectOnly = false,
        FRDGTextureHandle* OutSceneDepth = nullptr,
        bool bEnableDecals = false,
        FPathTracingGuides* OutGuides = nullptr);

    uint32 SamplesPerPixel = 1;
    uint32 MaxBounces = 4;
    uint32 RRStartBounce = 2;
    uint32 EmissiveRISCandidates = 8;
    bool bEnableEmissiveNEE = true;
    bool bEnableSky = true;
    bool bEnablePSR = true;
    float PSRRoughnessThreshold = 0.08f;

private:
    FRenderPassDesc Desc;
    bool bHardwareRayQueryAvailable = false;
    FRHIComputePipelineStateRef PathTracingPSO;
    FRHIGraphicsPipelineStateRef DepthBlitPSO;
    FRHISamplerRef LinearRepeatSampler;
    FRHISamplerRef LinearClampSampler;
    FRHIBufferRef UniformBuffers[GMaxFramesInFlight];
    FRHIBufferRef PointLightBuffers[GMaxFramesInFlight];
    FRHIBufferRef DecalBuffers[GMaxFramesInFlight];
};

class FDirectRayTracingPass final : public FRenderPass
{
public:
    FDirectRayTracingPass();

    const FRenderPassDesc& GetDesc() const override { return Desc; }
    FPassMemoryFootprint GetMemoryFootprint(const FIntPoint& ViewportSize) const override;

private:
    FRenderPassDesc Desc;
};

class FReSTIRPTPass final : public FRenderPass
{
public:
    static constexpr uint32 MaxPTPointLights = 64;

    FReSTIRPTPass();

    const FRenderPassDesc& GetDesc() const override { return Desc; }
    FPassMemoryFootprint GetMemoryFootprint(const FIntPoint& ViewportSize) const override;
    void ResetHistoryResources() override;

    bool Initialize(class FDynamicRHI& RHI);
    void Shutdown();

    bool IsHardwareRayQueryAvailable() const { return bHardwareRayQueryAvailable; }

    FRDGTextureHandle AddToRDG(
        FRDGBuilder& Builder,
        const FScene& Scene,
        const FGPUScene& GPUScene,
        const FSceneView& View,
        uint64 FrameIndex,
        FRDGTextureHandle* OutSceneDepth = nullptr,
        bool bEnableDecals = false,
        FPathTracingGuides* OutGuides = nullptr);

    uint32 SamplesPerPixel = 1;
    uint32 MaxBounces = 4;
    uint32 RRStartBounce = 2;
    uint32 EmissiveRISCandidates = 8;
    uint32 MaxTemporalM = 20;
    uint32 SpatialNeighbors = 2;
    uint32 SpatialRadiusPx = 16;
    bool bEnableTemporalReuse = true;
    bool bEnableSpatialReuse = true;
    bool bEnableEmissiveNEE = true;
    bool bEnableSky = true;
    bool bEnablePSR = true;
    float PSRRoughnessThreshold = 0.08f;

private:
    bool EnsureHistoryResources(class FDynamicRHI& RHI, uint32 W, uint32 H);

    FRenderPassDesc Desc;
    bool bHardwareRayQueryAvailable = false;
    FRHIComputePipelineStateRef InitialPSO;
    FRHIComputePipelineStateRef TemporalPSO;
    FRHIComputePipelineStateRef SpatialPSO;
    FRHIComputePipelineStateRef ResolvePSO;
    FRHIGraphicsPipelineStateRef DepthBlitPSO;
    FRHISamplerRef LinearRepeatSampler;
    FRHISamplerRef LinearClampSampler;
    FRHIBufferRef UniformBuffers[GMaxFramesInFlight];
    FRHIBufferRef PointLightBuffers[GMaxFramesInFlight];
    FRHIBufferRef DecalBuffers[GMaxFramesInFlight];

    FRHIBufferRef SurfaceHistory[2];
    FRHIBufferRef ReservoirHistory[2];
    FRHIBufferRef InitReservoirBuf;
    FRHIBufferRef SpatialReservoirBuf;
    FIntPoint CachedSize{ 0, 0 };
    uint32 HistoryReadIdx = 0;
    bool bHistoryValid[2]{ false, false };
    bool bHasRenderedAnyFrame = false;
    FMatrix PrevViewProjUnjit = FMatrix::Identity();
    FVector PrevCameraPos = FVector::ZeroVector();
    bool bHasPrevCamera = false;
};

class FProgressiveAccumulationPass final : public FRenderPass
{
public:
    FProgressiveAccumulationPass();

    const FRenderPassDesc& GetDesc() const override { return Desc; }
    FPassMemoryFootprint GetMemoryFootprint(const FIntPoint& ViewportSize) const override;
    void ResetHistoryResources() override;

    bool Initialize(class FDynamicRHI& RHI);
    void Shutdown();

    FRDGTextureHandle AddToRDG(
        FRDGBuilder& Builder,
        FRDGTextureHandle InputHDR,
        const FSceneView& View,
        uint64 StateHash);

    uint32 GetAccumulatedFrames() const { return AccumulatedFrames; }
    bool IsFrozenThisFrame() const { return bFrozenThisFrame; }
    uint32 MaxAccumFrames = 0; // 0 = unlimited

private:
    bool EnsureAccumTexture(class FDynamicRHI& RHI, uint32 W, uint32 H);

    FRenderPassDesc Desc;
    FRHIComputePipelineStateRef AccumPSO;
    FRHITextureRef AccumTexture;
    FIntPoint CachedSize{ 0, 0 };
    bool bAccumInitialized = false;
    bool bFrozenThisFrame = false;
    uint32 AccumulatedFrames = 0;
    uint64 LastStateHash = 0;
    FMatrix LastViewProjUnjit = FMatrix::Identity();
};
