#pragma once

#include "RenderPass.h"
#include "Scene.h"

enum class EGIBlendMode : uint32
{
    Off      = 0,
    SSGI     = 1,
    DDGI     = 2,
    Hybrid   = 3,
    ReSTIRGI = 4
};

class FLightingCompositePass final : public FRenderPass
{
public:
    FLightingCompositePass();

    const FRenderPassDesc& GetDesc() const override { return Desc; }
    FPassMemoryFootprint GetMemoryFootprint(const FIntPoint& ViewportSize) const override;

    bool Initialize(class FDynamicRHI& RHI);
    void Shutdown();
    void ResetHistoryResources() override {}

    void AddToRDG(
        FRDGBuilder& Builder,
        const FGBufferTargets& GBuffer,
        FRDGTextureHandle DirectHDR,
        FRDGTextureHandle SSGIIrradiance,
        FRDGTextureHandle DDGIIrradiance,
        FRDGTextureHandle OutputCompositeHDR,
        const FSceneView& View,
        EGIBlendMode Mode,
        float GIIntensity = 1.0f,
        float SkyIBLScale = 1.0f,
        FRDGTextureHandle SpecReflHDR = {},
        FRDGTextureHandle BRDFLUT = {},
        const FScene* Scene = nullptr,
        const class FGPUScene* GPUScene = nullptr,
        uint64 FrameIndex = 0);

private:
    FRenderPassDesc Desc;
    FRHISamplerRef LinearClampSampler;
    FRHISamplerRef LinearRepeatSampler;
    FRHISamplerRef NearestClampSampler;
    FRHIComputePipelineStateRef CompositePSO;
    bool bHardwareRayQueryAvailable = false;
    FRHIBufferRef UniformBuffers[GMaxFramesInFlight];
    uint64 FrameCounter = 0;
};
