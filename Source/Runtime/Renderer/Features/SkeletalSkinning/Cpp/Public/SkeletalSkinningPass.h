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
    uint32 AlbedoTexIdx = 0xFFFFu;
    float AlphaCutoff = 0.5f;
    bool bAlphaMasked = false;
};

struct FSkinnedRTInstanceInput
{
    FRHIBufferRef VertexBuffer;
    FRHIBufferRef IndexBuffer;
    FRHIBufferRef TriMaterialBuffer;
    FRHIBufferRef MaterialBuffer;
    FRDGBufferHandle VertexBufferHandle;
    uint32 VertexCount = 0;
    uint32 TriangleCount = 0;
    FMatrix LocalToWorld = FMatrix::Identity();
    uint32 AlbedoTexIdx = 0xFFFFu;
    FVector BaseColor = FVector(0.8f, 0.8f, 0.8f);
    float Roughness = 0.5f;
    bool bHasAlphaMasked = false;
};

class FSkeletalSkinningPass final : public FRenderPass
{
public:
    static constexpr uint32 MaxBones     = FSkeletonData::MaxGpuBones; // 512
    static constexpr uint32 MaxInstances = 16;

    FSkeletalSkinningPass();

    const FRenderPassDesc& GetDesc() const override { return Desc; }
    FPassMemoryFootprint GetMemoryFootprint(const FIntPoint& ViewportSize) const override;

    bool Initialize(class FDynamicRHI& RHI);
    void Shutdown();
    void ResetHistoryResources();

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
    const TArray<FSkinnedRTInstanceInput>& GetRTInputs() const { return LastRTInputs; }

private:
    struct FAssetRestCache
    {
        FRHIBufferRef RestVertexBuffer;
        FRHIBufferRef IndexBuffer;
        FRHIBufferRef RTTriangleMaterialBuffer;
        FRHIBufferRef RTMaterialBuffer;
        FRHIBufferRef MorphDataBuffer; // Sparse per-vertex ranges + FMorphDeltaGPU table (M30-4)
        uint32 MorphTargetCount = 0;
        uint32 CachedTextureBindingSignature = 0;
        uint32 VertexCount = 0;
        uint32 IndexCount = 0;
        uint32 BoneCount = 0;
    };

    struct FInstanceSkinState
    {
        const UStaticMesh* SourceMesh = nullptr;
        FRHIBufferRef SkinnedVertexBuffers[2]; // Per-instance ping-pong Curr & Prev
        FRHIBufferRef BoneBuffers[GMaxFramesInFlight];
        FRHIBufferRef MorphWeightBuffers[GMaxFramesInFlight]; // M30-4 per-instance per-frame weights
        ERHIAccess LastSkinnedAccess[2]{ ERHIAccess::Unknown, ERHIAccess::Unknown };
        uint32 PingPongIdx = 0;
        uint32 ActiveCurrBufIdx = 0;
        uint32 ActivePrevBufIdx = 0;
        bool bHasPrevFrame = false;
        bool bPrevValidForDraw = false;
    };

    FAssetRestCache* GetOrCreateRestCache(class FDynamicRHI& RHI, const UStaticMesh* Mesh);
    FInstanceSkinState* GetOrCreateInstanceState(class FDynamicRHI& RHI, uint64 InstanceKey, const UStaticMesh* Mesh, const FAssetRestCache& Rest);

    FRenderPassDesc Desc;
    FRHIComputePipelineStateRef SkinningPSO;
    FRHIComputePipelineStateRef TangentRecomputePSO;
    FRHIGraphicsPipelineStateRef GBufferPSO;
    FRHISamplerRef LinearRepeatSampler;
    FRHIBufferRef DrawMatrixBuffers[GMaxFramesInFlight];

    struct FPendingRestUpload
    {
        FRHIBufferRef DstBuffer;
        TArray<uint8> Bytes;
    };

    TMap<const UStaticMesh*, FAssetRestCache> AssetRestCaches;
    TMap<uint64, FInstanceSkinState> InstanceStates;
    TMap<uint64, FRDGBufferHandle> FrameSkinnedVBHandles;
    TMap<uint64, FRDGBufferHandle> FramePrevSkinnedVBHandles;
    TArray<FPendingRestUpload> PendingRestUploads;
    TArray<FSkinnedShadowDrawItem> LastShadowDrawItems;
    TArray<FSkinnedRTInstanceInput> LastRTInputs;
};
