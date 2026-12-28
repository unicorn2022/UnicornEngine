#pragma once

#include "RenderPass.h"
#include "Scene.h"

class FSkeletalSkinningPass final : public FRenderPass
{
public:
    static constexpr uint32 MaxBones     = 8;
    static constexpr uint32 MaxInstances = 16;

    FSkeletalSkinningPass();

    const FRenderPassDesc& GetDesc() const override { return Desc; }
    FPassMemoryFootprint GetMemoryFootprint(const FIntPoint& ViewportSize) const override;

    bool Initialize(class FDynamicRHI& RHI);
    void Shutdown();

    void AddSkinningComputeToRDG(
        FRDGBuilder& Builder,
        const FScene& Scene,
        const FSceneView& View,
        uint64 FrameIndex);

    void AddGBufferDrawToRDG(
        FRDGBuilder& Builder,
        const FGBufferTargets& GBuffer,
        const FScene& Scene,
        const FSceneView& View,
        uint64 FrameIndex);

private:
    bool BuildProceduralCharacter(class FDynamicRHI& RHI);

    FRenderPassDesc Desc;
    FRHIComputePipelineStateRef SkinningPSO;
    FRHIGraphicsPipelineStateRef GBufferPSO;
    FRHIBufferRef RestVertexBuffer;
    FRHIBufferRef SkinnedVertexBuffer;
    FRHIBufferRef IndexBuffer;
    FRHIBufferRef BoneBuffers[GMaxFramesInFlight];
    FRHIBufferRef DrawMatrixBuffers[GMaxFramesInFlight];
    uint32 VertsPerChar = 0;
    uint32 IndicesPerChar = 0;
    bool bSkinnedBufInitialized = false;
    FMatrix InvBindPose[MaxBones];
};
