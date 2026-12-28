#pragma once

#include "RenderPass.h"
#include "Scene.h"

struct FSkinnedShadowDrawItem
{
    FRHIBufferRef VertexBuffer;
    FRHIBufferRef IndexBuffer;
    uint32 IndexCount = 0;
    uint32 FirstIndex = 0;
    uint64 VertexBufferOffset = 0;
    FMatrix LocalToWorld = FMatrix::Identity();
};

class FSkeletalSkinningPass final : public FRenderPass
{
public:
    static constexpr uint32 MaxBones     = FSkeletonData::MaxGpuBones; // 128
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

    const TArray<FSkinnedShadowDrawItem>& GetShadowDrawItems() const { return LastShadowDrawItems; }

private:
    struct FAssetSkinCache
    {
        FRHIBufferRef RestVertexBuffer;
        FRHIBufferRef SkinnedVertexBuffers[2]; // Ping-pong Curr & Prev for exact vertex motion vectors
        FRHIBufferRef IndexBuffer;
        FRHIBufferRef BoneBuffers[GMaxFramesInFlight];
        uint32 VertexCount = 0;
        uint32 IndexCount = 0;
        uint32 BoneCount = 0;
        uint32 PingPongIdx = 0;
        bool bHasPrevFrame = false;
    };

    bool BuildProceduralCharacter(class FDynamicRHI& RHI);
    FAssetSkinCache* GetOrCreateAssetCache(class FDynamicRHI& RHI, const UStaticMesh* Mesh);

    FRenderPassDesc Desc;
    FRHIComputePipelineStateRef SkinningPSO;
    FRHIGraphicsPipelineStateRef GBufferPSO;
    FRHISamplerRef LinearRepeatSampler;
    FRHIBufferRef RestVertexBuffer;
    FRHIBufferRef SkinnedVertexBuffer;
    FRHIBufferRef IndexBuffer;
    FRHIBufferRef BoneBuffers[GMaxFramesInFlight];
    FRHIBufferRef DrawMatrixBuffers[GMaxFramesInFlight];
    uint32 VertsPerChar = 0;
    uint32 IndicesPerChar = 0;
    bool bSkinnedBufInitialized = false;
    FMatrix InvBindPose[8];

    TMap<const UStaticMesh*, FAssetSkinCache> AssetCaches;
    TArray<FSkinnedShadowDrawItem> LastShadowDrawItems;
};
