#pragma once

#include "RenderPass.h"
#include "Scene.h"
#include "CascadedShadowPass.h"

class FDynamicRHI;
class FGPUScene;

// ============================================================================
// UE 5.9 MegaLights Stochastic Direct Lighting & Ray-Traced Soft Shadow Pass
// - Alternative DeferredLighting stage implementation supporting hundreds of
//   area/point lights at constant O(1) rays/pixel via RIS + spatio-temporal denoise.
// ============================================================================
class FMegaLightsPass final : public FRenderPass
{
public:
    static constexpr uint32 MaxMegaLocalLights = 1024;

    FMegaLightsPass();

    const FRenderPassDesc& GetDesc() const override { return Desc; }
    FPassMemoryFootprint GetMemoryFootprint(const FIntPoint& ViewportSize) const override;
    void ResetHistoryResources() override;

    bool Initialize(FDynamicRHI& RHI);
    void Shutdown();

    FRDGTextureHandle AddToRDG(
        FRDGBuilder& Builder,
        const FGBufferTargets& GBuffer,
        const FScene& Scene,
        const FSceneView& View,
        uint64 FrameIndex = 0,
        const FCascadedShadowData* ShadowData = nullptr,
        const FGPUScene* GPUScene = nullptr,
        bool bSuppressDiffuseIBL = false);

    float SourceRadiusCm    = 8.0f;
    float TemporalMaxFrames = 12.0f;

private:
    bool EnsureHistoryResources(FDynamicRHI& RHI, uint32 Width, uint32 Height);

    FRenderPassDesc Desc;
    FRHIComputePipelineStateRef SampleAndTracePSO;
    FRHIComputePipelineStateRef DenoiseResolvePSO;
    FRHIBufferRef UniformBuffers[GMaxFramesInFlight];
    FRHIBufferRef LocalLightBuffers[GMaxFramesInFlight];
    FRHIBufferRef ReservoirBuffers[2];
    FRHITextureRef DirectHistory[2];
    FRHITextureRef PrevDepthNormal[2];
    FRHISamplerRef NearestClampSampler;
    FRHISamplerRef LinearClampSampler;
    FRHISamplerRef LinearRepeatSampler;
    FIntPoint CachedSize{ 0, 0 };
    uint32 HistoryReadIdx = 0;
    bool bHistoryValid[2]{ false, false };
    bool bHardwareRayQuery = false;
};
