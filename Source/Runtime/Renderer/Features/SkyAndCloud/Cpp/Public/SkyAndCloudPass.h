#pragma once

#include "RenderPass.h"
#include "Scene.h"

class FSkyAndCloudPass final : public FRenderPass
{
public:
    FSkyAndCloudPass();

    const FRenderPassDesc& GetDesc() const override { return Desc; }
    FPassMemoryFootprint GetMemoryFootprint(const FIntPoint& ViewportSize) const override;

    bool Initialize(class FDynamicRHI& RHI);
    void Shutdown();

    FRDGTextureHandle AddToRDG(
        FRDGBuilder& Builder,
        FRDGTextureHandle InputHDR,
        FRDGTextureHandle SceneDepth,
        const FScene& Scene,
        const FSceneView& View,
        uint64 FrameIndex);

    float CloudCoverage = 0.48f;
    float CloudDensity = 0.85f;
    float WindSpeed = 1.0f;
    float AerialFogDensity = 0.000045f;

private:
    static constexpr uint32 TransmittanceW = 256;
    static constexpr uint32 TransmittanceH = 64;
    static constexpr uint32 MultiScatSize  = 32;
    static constexpr uint32 SkyViewW       = 192;
    static constexpr uint32 SkyViewH       = 108;

    FRenderPassDesc Desc;
    FRHIComputePipelineStateRef TransmittanceLUTPSO;
    FRHIComputePipelineStateRef MultiScatteringLUTPSO;
    FRHIComputePipelineStateRef SkyViewLUTPSO;
    FRHITextureRef TransmittanceLUTTex;
    FRHITextureRef MultiScatteringLUTTex;
    FRHITextureRef SkyViewLUTTex;
    FRHISamplerRef NearestSampler;
    FRHISamplerRef LinearClampSampler;
    FRHIComputePipelineStateRef SkyCloudPSO;
    FRHIBufferRef UniformBuffers[GMaxFramesInFlight];
    FRHIBufferRef AtmUniformBuffers[GMaxFramesInFlight];

    bool bStaticLUTsValid = false;
    bool bSkyViewLUTValid = false;
    FVector CachedSunDir{ 0.0f, 0.0f, 1.0f };
    FVector CachedSunColor{ 1.0f, 1.0f, 1.0f };
    float   CachedSunIntensity = -1.0f;
    float   CachedAltitudeKm = -1.0f;
};
