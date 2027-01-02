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
    void ResetHistoryResources() override;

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
        FRDGTextureHandle PrevCompositeHDR = {},
        const FScene* Scene = nullptr,
        const class FGPUScene* GPUScene = nullptr,
        uint64 FrameIndex = 0,
        bool bEnableSpecTemporal = true,
        FRHIBufferRef SharedSHARCUniformBuf = nullptr,
        FRHIBufferRef SharedSHARCTableBuf = nullptr);

private:
    void EnsureSpecHistoryResources(class FDynamicRHI& RHI, uint32 W, uint32 H);

    static constexpr uint32 SkyIBLSize = 128;
    static constexpr uint32 SkyIBLMipCount = 5;
    static constexpr uint32 BRDFLUTSize = 128;

    FRenderPassDesc Desc;
    FRHISamplerRef LinearClampSampler;
    FRHISamplerRef LinearRepeatSampler;
    FRHISamplerRef NearestClampSampler;
    FRHIComputePipelineStateRef CompositePSO;
    FRHIComputePipelineStateRef SpecReflPSO;
    FRHIComputePipelineStateRef SpecSpatialReusePSO;
    FRHIComputePipelineStateRef SpecReflTemporalPSO;
    FRHIBufferRef SpecReservoirBuffer;
    FRHIBufferRef SpecSpatialReservoirBuffer;
    FRHIBufferRef SpecReservoirHistory[2];
    FRHIBufferRef SpecTemporalUniformBuffers[GMaxFramesInFlight];
    FRHIComputePipelineStateRef SkyMip0PSO;
    FRHIComputePipelineStateRef SkyGGXPSO;
    FRHIComputePipelineStateRef BRDFLUTPSO;
    FRHITextureRef SkyEnvMip0Tex;
    FRHITextureRef PrefilteredSkyTex;
    FRHITextureRef BRDFLUTTex;
    FRHITextureRef SpecReflHistory[2];
    FRHITextureRef SpecReflDepthNormHistory[2];
    bool bSpecHistoryValid[2]{ false, false };
    uint32 SpecHistoryIdx = 0;
    FIntPoint CachedSpecSize{ 0, 0 };
    bool bHardwareRayQueryAvailable = false;
    bool bBRDFLUTInitialized = false;
    bool bSkyIBLInitialized = false;
    FVector CachedSunDir{ 0.0f, 0.0f, 0.0f };
    float CachedSunIntensity = -1.0f;
    FRHIBufferRef UniformBuffers[GMaxFramesInFlight];
    uint64 FrameCounter = 0;
};
