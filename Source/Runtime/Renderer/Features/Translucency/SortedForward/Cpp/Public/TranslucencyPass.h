#pragma once

#include "RenderPass.h"
#include "Scene.h"

class FTranslucencyPass final : public FRenderPass
{
public:
    static constexpr uint32 MaxTranslucentObjects = 128;
    static constexpr uint32 MaxForwardLights = 8;

    FTranslucencyPass();

    const FRenderPassDesc& GetDesc() const override { return Desc; }
    FPassMemoryFootprint GetMemoryFootprint(const FIntPoint& ViewportSize) const override;

    bool Initialize(class FDynamicRHI& RHI);
    void Shutdown();

    void AddToRDG(
        FRDGBuilder& Builder,
        FRDGTextureHandle TargetHDR,
        FRDGTextureHandle SceneDepth,
        const FScene& Scene,
        const FSceneView& View,
        uint64 FrameIndex);

private:
    struct FShapeMesh
    {
        FRHIBufferRef VertexBuffer;
        FRHIBufferRef IndexBuffer;
        uint32 IndexCount = 0;
    };

    bool CreateProceduralShapes(class FDynamicRHI& RHI);

    FRenderPassDesc Desc;
    FRHIGraphicsPipelineStateRef TranslucentPSO;
    FRHIGraphicsPipelineStateRef StaticMeshTranslucentPSO;
    FRHISamplerRef LinearRepeatSampler;
    FShapeMesh ShapeMeshes[3]; // 0=CrystalSphere, 1=GlassPanel, 2=EnergyCube
    FRHIBufferRef ViewBuffers[GMaxFramesInFlight];
    FRHIBufferRef ObjectBuffers[GMaxFramesInFlight];
    FRHIBufferRef AssetObjectBuffers[GMaxFramesInFlight];
};
