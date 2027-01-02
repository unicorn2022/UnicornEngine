#pragma once

#include "RenderPass.h"
#include "Scene.h"

enum class EPinInspectMode : uint32
{
    RawPassthrough   = 0,
    Albedo           = 1,
    Metallic         = 2,
    WorldNormal      = 3,
    Roughness        = 4,
    SceneDepth       = 5,
    HiZPyramid       = 6,
    ShadowAtlas      = 7,
    HDRACES          = 8,
    MotionVector     = 9,
    AmbientOcclusion = 10,
    GrayscaleR       = 11,
    UintHash         = 12,
    ClearCoat        = 13,
    EmissiveACES     = 14,
    Luminance        = 15,
    MotionU          = 16,
    MotionV          = 17,
    OctNormalRaw     = 18,
    UintClusterID    = 19,
    UintPrimID       = 20,
    RawFloatDump     = 21,
    UintMaterialDepth = 22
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
        float Exposure = 1.25f,
        uint32 ChannelMask = 0xFu) const;

    void RecordRawDumpDraw(
        FRHICommandList& Cmd,
        const FRHITextureRef& SrcTex,
        const FRHITextureRef& DstFloatTex,
        const FIntPoint& DstSize,
        bool bIsUintSrc) const;

private:
    FRenderPassDesc Desc;
    FRHISamplerRef NearestSampler;
    FRHIGraphicsPipelineStateRef InspectPSO;
    FRHIGraphicsPipelineStateRef InspectUintPSO;
    FRHIGraphicsPipelineStateRef PreviewPSO;
    FRHIGraphicsPipelineStateRef PreviewUintPSO;
    FRHIGraphicsPipelineStateRef RawDumpPSO;
    FRHIGraphicsPipelineStateRef RawDumpUintPSO;
};
