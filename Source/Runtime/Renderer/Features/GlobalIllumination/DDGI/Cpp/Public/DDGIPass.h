#pragma once

#include "RenderPass.h"
#include "Scene.h"
#include "CascadedShadowPass.h"
#include "GPUScene.h"

class FDDGIPass final : public FRenderPass
{
public:
    static constexpr uint32 ProbeCountX = 16;
    static constexpr uint32 ProbeCountY = 8;
    static constexpr uint32 ProbeCountZ = 16;
    static constexpr uint32 TotalProbes = ProbeCountX * ProbeCountY * ProbeCountZ; // 2,048
    static constexpr uint32 RaysPerProbe = 128;
    static constexpr uint32 AtlasProbesX = 64;
    static constexpr uint32 AtlasProbesY = 32; // 64*32 = 2,048
    static constexpr uint32 IrrTileSize = 10;  // 8x8 interior + 1px border
    static constexpr uint32 VisTileSize = 18;  // 16x16 interior + 1px border
    static constexpr uint32 IrrAtlasW = AtlasProbesX * IrrTileSize; // 640
    static constexpr uint32 IrrAtlasH = AtlasProbesY * IrrTileSize; // 320
    static constexpr uint32 VisAtlasW = AtlasProbesX * VisTileSize; // 1152
    static constexpr uint32 VisAtlasH = AtlasProbesY * VisTileSize; // 576
    static constexpr uint32 MaxDDGIPointLights = 64;

    FDDGIPass();

    const FRenderPassDesc& GetDesc() const override { return Desc; }
    FPassMemoryFootprint GetMemoryFootprint(const FIntPoint& ViewportSize) const override;

    bool Initialize(class FDynamicRHI& RHI);
    void Shutdown();

    FRDGTextureHandle AddToRDG(
        FRDGBuilder& Builder,
        const FGBufferTargets& GBuffer,
        const FScene& Scene,
        const FSceneView& View,
        const FCascadedShadowData* ShadowData,
        const FBox& SceneBounds,
        FRDGTextureHandle* OutIrradianceAtlas = nullptr,
        uint64 FrameIndex = 0,
        const FGPUScene* GPUScene = nullptr);

    float Hysteresis = 0.97f;
    float NormalBiasCm = 14.0f;
    uint32 MaxBounces = 4;
    bool IsUsingHardwareRayQuery() const { return bHardwareRayQueryAvailable; }

private:
    FRenderPassDesc Desc;
    FRHISamplerRef LinearClampSampler;
    FRHISamplerRef LinearRepeatSampler;
    FRHISamplerRef NearestClampSampler;
    FRHIComputePipelineStateRef RayTracePSO;
    FRHIComputePipelineStateRef UpdateIrradiancePSO;
    FRHIComputePipelineStateRef UpdateVisibilityPSO;
    FRHIComputePipelineStateRef EvaluatePSO;

    FRHITextureRef IrradianceAtlas[2]; // R16G16B16A16_SFLOAT (640x320)
    FRHITextureRef VisibilityAtlas[2]; // R16G16_SFLOAT (1152x576)
    FRHIBufferRef ProbeDataBuffer;     // 2048 x 16B
    FRHIBufferRef RayRadianceBuffer;   // 2048 x 64 x 16B
    FRHIBufferRef VolumeUniformBuffers[GMaxFramesInFlight];
    FRHIBufferRef PointLightBuffers[GMaxFramesInFlight];

    uint32 AtlasReadIdx = 0;
    uint32 FrameSlot = 0;
    uint32 FrameCounter = 0;
    bool bHasPrevAtlas = false;
    bool bAtlasInitialized[2]{ false, false };
    bool bHardwareRayQueryAvailable = false;
};
