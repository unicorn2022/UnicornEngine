#pragma once

#include "RenderPass.h"
#include "Scene.h"

enum class EPinInspectMode : uint32
{
    RawPassthrough = 0,
    Albedo         = 1,
    Metallic       = 2,
    WorldNormal    = 3,
    Roughness      = 4,
    SceneDepth     = 5,
    HiZPyramid     = 6,
    ShadowAtlas    = 7,
    HDRACES        = 8,
    MotionVector   = 9,
    AmbientOcclusion = 10,
    GrayscaleR     = 11,
    UintHash       = 12
};

class FPinInspectPass final : public FRenderPass
{
public:
    FPinInspectPass();

    const FRenderPassDesc& GetDesc() const override { return Desc; }
    FPassMemoryFootprint GetMemoryFootprint(const FIntPoint& /*ViewportSize*/) const override { return {}; }

    bool Initialize(class FDynamicRHI& RHI, EPixelFormat OutputFormat);
    void Shutdown();

    void AddToRDG(
        FRDGBuilder& Builder,
        FRDGTextureHandle SourceTex,
        FRDGTextureHandle OutputTarget,
        const FSceneView& View,
        EPinInspectMode Mode,
        float Exposure = 1.25f);

    void RecordPreviewDraw(
        FRHICommandList& Cmd,
        const FRHITextureRef& SrcTex,
        const FRHITextureRef& DstPreviewTex,
        const FIntPoint& DstSize,
        EPinInspectMode Mode,
        float NearZ = 10.0f,
        float Exposure = 1.25f) const;

private:
    FRenderPassDesc Desc;
    FRHISamplerRef NearestSampler;
    FRHIGraphicsPipelineStateRef InspectPSO;
    FRHIGraphicsPipelineStateRef InspectUintPSO;
    FRHIGraphicsPipelineStateRef PreviewPSO;
    FRHIGraphicsPipelineStateRef PreviewUintPSO;
};
