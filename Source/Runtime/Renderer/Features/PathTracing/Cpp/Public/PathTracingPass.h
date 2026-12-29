#pragma once

#include "RenderPass.h"
#include "Scene.h"
#include "GPUScene.h"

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
        bool bEnableDecals = false);

    uint32 SamplesPerPixel = 1;
    uint32 MaxBounces = 8;
    uint32 RRStartBounce = 3;
    uint32 EmissiveRISCandidates = 32;
    bool bEnableEmissiveNEE = true;
    bool bEnableSky = true;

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
    uint32 MaxAccumFrames = 0; // 0 = unlimited

private:
    bool EnsureAccumTexture(class FDynamicRHI& RHI, uint32 W, uint32 H);

    FRenderPassDesc Desc;
    FRHIComputePipelineStateRef AccumPSO;
    FRHITextureRef AccumTexture;
    FIntPoint CachedSize{ 0, 0 };
    bool bAccumInitialized = false;
    uint32 AccumulatedFrames = 0;
    uint64 LastStateHash = 0;
    FMatrix LastViewProjUnjit = FMatrix::Identity();
};
