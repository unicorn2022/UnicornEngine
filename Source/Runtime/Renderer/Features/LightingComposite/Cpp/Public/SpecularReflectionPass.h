#pragma once

#include "RenderPass.h"
#include "Scene.h"

class FDynamicRHI;
class FGPUScene;

struct FSpecularReflectionOutput
{
    FRDGTextureHandle SpecularHDR;
    FRDGTextureHandle BRDFLUT;
};

class FSpecularReflectionPass final : public FRenderPass
{
public:
    FSpecularReflectionPass();

    const FRenderPassDesc& GetDesc() const override { return Desc; }
    FPassMemoryFootprint GetMemoryFootprint(const FIntPoint& ViewportSize) const override;
    void ResetHistoryResources() override;

    bool Initialize(FDynamicRHI& RHI);
    void Shutdown();

    FSpecularReflectionOutput AddToRDG(
        FRDGBuilder& Builder,
        const FGBufferTargets& GBuffer,
        FRDGTextureHandle PrevCompositeHDR,
        const FSceneView& View,
        float SkyIBLScale = 1.0f,
        const FScene* Scene = nullptr,
        const FGPUScene* GPUScene = nullptr,
        uint64 FrameIndex = 0,
        bool bEnableSpecTemporal = true,
        FRHIBufferRef SharedSHARCUniformBuf = nullptr,
        FRHIBufferRef SharedSHARCTableBuf = nullptr,
        FRDGBufferHandle SharedSHARCTableHandle = {},
        FRDGBufferHandle SharedSHARCSH1Handle = {});

    bool IsHardwareRayQueryAvailable() const { return bHardwareRayQueryAvailable; }

private:
    void EnsureSpecHistoryResources(FDynamicRHI& RHI, uint32 W, uint32 H);

    static constexpr uint32 SkyIBLSize = 128;
    static constexpr uint32 SkyIBLMipCount = 5;
    static constexpr uint32 BRDFLUTSize = 128;

    FRenderPassDesc Desc;
    FRHISamplerRef LinearClampSampler;
    FRHISamplerRef LinearRepeatSampler;
    FRHISamplerRef NearestClampSampler;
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
    FVector CachedSunCol{ 0.0f, 0.0f, 0.0f };
    float CachedSunIntensity = -1.0f;
    FVector CachedPrevCameraPos{ 0.0f, 0.0f, 0.0f };
    bool bHasCachedPrevCamera = false;
    FRHIBufferRef UniformBuffers[GMaxFramesInFlight];
    uint64 FrameCounter = 0;
};
