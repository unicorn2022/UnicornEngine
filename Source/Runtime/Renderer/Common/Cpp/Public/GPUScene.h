#pragma once

#include "Scene.h"
#include "SharedGpuTypes.h"
#include "RDGBuilder.h"
#include "NanitePageStreaming.h"

struct FSkinnedRTInstanceInput;

// Unified GPU scene pool: geometry & meshlet clusters are deduplicated per UStaticMesh asset;
// scene instances reference shared model clusters without duplicating mesh data.
// Also owns optional RayQuery BLAS/TLAS (double-buffered for dynamic sync), GPU dynamic
// emissive triangle CDF table, and a 32x16x32 surface voxel cache fallback for DDGI.
class FGPUScene
{
public:
    static constexpr uint32 VoxelGridDimX = 32;
    static constexpr uint32 VoxelGridDimY = 16;
    static constexpr uint32 VoxelGridDimZ = 32;
    static constexpr uint32 MaxSkinnedRTInstances = 32;
    static constexpr uint32 kNaniteVirtualPageSizeBytes = 128u * 1024u; // 128 KB fixed virtual cluster page
    static constexpr uint32 kMaxNanitePageFaultRequests = 4096u;

    void UploadFromScene(FDynamicRHI& RHI, const FScene& Scene);
    bool SyncInstanceTransforms(class FRHICommandList& Cmd, const FScene& Scene, bool* OutTLASDirty = nullptr, bool* OutEmissiveDirty = nullptr, FDynamicRHI* OptionalRHI = nullptr);
    void AddDynamicSyncToRDG(
        FRDGBuilder& Builder,
        FDynamicRHI& RHI,
        const FScene& Scene,
        TSpan<const FSkinnedRTInstanceInput> SkinnedInputs,
        uint64 FrameIndex);
    void Shutdown();

    // Pure CPU helper for unit testing M21-1 stop-motion vector zeroing
    static bool UpdateInstanceTransformCpu(
        FGPUSceneInstance& Inst,
        const FVector& LocalCenter,
        float LocalRadius,
        bool bVisible,
        const FMatrix& LocalToWorld,
        uint8& InOutMovedLastFrame,
        bool* OutTLASDirty = nullptr);

    bool IsValid() const
    {
        return MeshletInstanceCount > 0 && InstanceBuffer && MeshletBuffer &&
               MeshletInstanceBuffer && VertexPoolBuffer && IndexPoolBuffer && MaterialBuffer;
    }
    bool HasAccelerationStructure() const
    {
        return TLAS != nullptr && RTIndexBuffer != nullptr &&
               RTTriangleMaterialBuffer != nullptr && RTInstanceInfoBuffer != nullptr;
    }
    bool HasVoxelGrid() const { return VoxelGridBuffer != nullptr && bHasVoxelGridData; }
    bool HasEmissiveTriangles() const { return EmissiveTriangleBuffer != nullptr && EmissiveTriangleCount > 0; }
    bool HasAlphaMaskedMaterials() const { return bHasAlphaMaskedMaterials; }
    bool HasActiveDitherOverrides() const { return bHasActiveDitherOverrides; }
    bool HasActiveVisualOverrides() const { return bHasActiveVisualOverrides; }
    bool HasMaskedOrDitheredVisibility() const { return bHasAlphaMaskedMaterials || bHasActiveDitherOverrides; }
    uint32 GetEmissiveTriangleCount() const { return EmissiveTriangleCount; }
    uint32 GetActiveTLASSlot() const { return ActiveTLASSlot; }
    uint32 GetActiveSkinnedRTCount() const { return ActiveSkinnedRTCount; }
    FRHIBufferRef GetActiveSkinnedRTBuffer() const { return SkinnedRTInstBuffers[ActiveTLASSlot]; }
    FRHIBufferRef GetActiveInstanceOverrideBuffer() const
    {
        const uint32 Slot = ActiveTLASSlot % GMaxFramesInFlight;
        return InstanceOverrideBuffers[Slot] ? InstanceOverrideBuffers[Slot] : InstanceOverrideBuffers[0];
    }

    FRDGBufferHandle GetInstanceBufferRDG() const { return FrameInstanceBufferHandle; }
    FRDGBufferHandle GetEmissiveTriangleBufferRDG() const { return FrameEmissiveBufferHandle; }
    FRDGBufferHandle GetInstanceOverrideBufferRDG() const { return FrameOverrideBufferHandle; }
    void ClearFrameRDGHandles()
    {
        FrameInstanceBufferHandle = {};
        FrameEmissiveBufferHandle = {};
        FrameOverrideBufferHandle = {};
    }

    uint32 GetInstanceCount() const { return InstanceCount; }
    uint32 GetUniqueModelCount() const { return UniqueModelCount; }
    uint32 GetUniqueMeshletCount() const { return UniqueMeshletCount; }
    uint32 GetTotalMeshletInstances() const { return MeshletInstanceCount; }
    uint32 GetTotalBVHNodeCount() const { return TotalBVHNodeCount; }
    uint32 GetMaxBVHDepth() const { return MaxBVHDepth; }
    uint32 GetVirtualPageCount() const { return VirtualPageCount; }
    uint32 GetResidentPageCount() const { return ResidentPageCount; }
    uint64 GetCompressedStreamingArchiveBytes() const { return AsyncPageStreamer.GetTotalCompressedBytes(); }
    uint32 PumpVirtualPageStreaming(class FRHICommandList* OptionalCmd, uint64 FrameIndex);
    FNaniteAsyncPageStreamer& GetAsyncPageStreamer() { return AsyncPageStreamer; }
    const TArray<FNanitePageTableEntryGPU>& GetHostPageTableEntries() const { return HostPageTableEntries; }
    bool HasVirtualClusterPages() const
    {
        return ClusterPageTableBuffer && MeshletVirtualPageBuffer && PageFaultQueueBuffer && PageFaultCountBuffer && VirtualPageCount > 0;
    }
    bool HasClusterDAG() const
    {
        return ClusterLODInfoBuffer && BVHNodeBuffer && InstanceBVHRootBuffer && TotalBVHNodeCount > 0;
    }
    uint64 GetGpuPersistentBytes() const { return GpuPersistentBytes; }
    const TArray<FGPUSceneInstance>& GetCachedInstances() const { return CachedInstances; }

    FRHIBufferRef InstanceBuffer;
    FRHIBufferRef DirtyInstanceUploadBuffers[GMaxFramesInFlight];
    FRHIComputePipelineStateRef InstanceScatterPSO;
    uint32 PrevSkinnedRTCount[GMaxFramesInFlight]{};
    FRHIBufferRef MeshletBuffer;
    FRHIBufferRef ClusterLODInfoBuffer;
    FRHIBufferRef BVHNodeBuffer;
    FRHIBufferRef InstanceBVHRootBuffer;
    FRHIBufferRef MeshletInstanceBuffer;
    FRHIBufferRef MaterialBuffer;
    FRHIBufferRef VertexPoolBuffer;
    FRHIBufferRef IndexPoolBuffer;
    FRHIBufferRef MeshletUniqueVerticesBuffer;
    FRHIBufferRef MeshletLocalTrianglesBuffer;
    // UE 5.9 128 KB Virtual Geometry Cluster Page Streaming Pool + Background LZ4 & Ring Staging Queue
    FRHIBufferRef ClusterPageTableBuffer;
    FRHIBufferRef MeshletVirtualPageBuffer;
    FRHIBufferRef PageFaultQueueBuffer;
    FRHIBufferRef PageFaultCountBuffer;
    FRHIBufferRef PageStreamingStagingRingBuffer;
    FRHIBufferRef PageStreamingPhysicalPoolBuffer;
    FRHIBufferRef PageFaultReadbackBuffers[GMaxFramesInFlight];
    FRHIBufferRef PageFaultCountReadbackBuffers[GMaxFramesInFlight];
    bool bPageFaultReadbackReady[GMaxFramesInFlight]{};
    uint32 StagingRingCursor = 0;
    uint32 MaxPhysicalPagesCapacity = 0;
    FNaniteAsyncPageStreamer AsyncPageStreamer;
    TArray<FNanitePageTableEntryGPU> HostPageTableEntries;
    TArray<uint64> HostPageLastTouchedFrame;
    FRHIComputePipelineStateRef ClearPageFaultsPSO;
    FRHIComputePipelineStateRef ResolvePageFaultsPSO;
    uint32 StreamingPoolBudgetMB = 256;

    // Hardware RayQuery lookup buffers & acceleration structures
    FRHIBufferRef RTIndexBuffer;
    FRHIBufferRef RTTriangleMaterialBuffer;
    FRHIBufferRef RTTriangleEmissiveIndexBuffer;
    FRHIBufferRef RTInstanceInfoBuffer;
    FRHIBufferRef EmissiveTriangleBuffer;
    FRHIBufferRef EmissiveSourceBuffer;
    FRHIBufferRef EmissiveBlockSumsBuffer;
    TArray<FRHIAccelerationStructureRef> ModelBLASList;
    TArray<FRHIAccelerationStructureRef> ModelMaskedBLASList;
    FRHIAccelerationStructureRef TLAS;
    FRHIAccelerationStructureRef TLASSlots[GMaxFramesInFlight];
    FRHIBufferRef SkinnedRTInstBuffers[GMaxFramesInFlight];
    FRHIBufferRef InstanceOverrideBuffers[GMaxFramesInFlight];

    // Software fallback: 32x16x32 surface voxel albedo cache (float4: rgb=avg albedo+emissive, a=occupancy)
    FRHIBufferRef VoxelGridBuffer;
    FVector VoxelBoundsMin = FVector(-1000.0f, -1000.0f, 0.0f);
    FVector VoxelBoundsMax = FVector(1000.0f, 1000.0f, 600.0f);
    bool bHasVoxelGridData = false;
    bool bHasAlphaMaskedMaterials = false;
    bool bHasActiveDitherOverrides = false;
    bool bHasActiveVisualOverrides = false;

private:
    bool EnsureDynamicEmissivePipelines(FDynamicRHI& RHI);
    bool EnsureInstanceScatterPipeline(FDynamicRHI& RHI);

    uint32 InstanceCount = 0;
    uint32 UniqueModelCount = 0;
    uint32 UniqueMeshletCount = 0;
    uint32 MeshletInstanceCount = 0;
    uint32 TotalBVHNodeCount = 0;
    uint32 MaxBVHDepth = 0;
    uint32 VirtualPageCount = 0;
    uint32 ResidentPageCount = 0;
    uint32 EmissiveTriangleCount = 0;
    uint64 GpuPersistentBytes = 0;
    uint32 ActiveTLASSlot = 0;
    uint32 ActiveSkinnedRTCount = 0;
    uint64 TLASVersion = 0;
    uint64 SlotTLASVersion[GMaxFramesInFlight]{ 0, 0 };

    FRHIComputePipelineStateRef EmissiveTransformPSO;
    FRHIComputePipelineStateRef EmissiveBlockScanPSO;
    FRHIComputePipelineStateRef EmissiveGlobalScanPSO;
    FRHIComputePipelineStateRef EmissiveNormalizePSO;

    struct FSkinnedBLASSlotEntry
    {
        FRHIAccelerationStructureRef BLAS;
        const FRHIBuffer* BoundVertexBuffer = nullptr;
        uint32 VertexCount = 0;
        uint32 TriangleCount = 0;
        bool bOpaque = true;
    };

    TArray<FSkinnedBLASSlotEntry> SkinnedBLASSlots[GMaxFramesInFlight];

    struct FRTInstanceBinding
    {
        uint32 SceneInstanceIdx = 0;
        uint32 ModelIdx = 0;
        bool bMasked = false;
    };

    TArray<FRTInstanceBinding> CachedRTInstanceBindings;
    TArray<FInstanceMaterialOverrideGPU> CachedOverrides;
    TArray<uint32> DirtyOverrideIndices[GMaxFramesInFlight];
    TArray<FGPUSceneInstance> CachedInstances;
    TArray<const FPrimitiveSceneProxy*> InstanceProxies;
    TArray<float> CachedLocalRadii;
    TArray<FVector> CachedLocalCenters;
    TArray<uint8> CachedMovedLastFrame;
    TArray<uint8> CachedVisibleFlags;
    TArray<uint32> CachedInstanceModelIndices;
    TArray<FMatrix> CachedWorldMatrices;
    TArray<uint8> CachedModelHasAlphaMasked;
    TArray<uint8> CachedInstanceHasEmissive;
    FRDGBufferHandle FrameInstanceBufferHandle;
    FRDGBufferHandle FrameEmissiveBufferHandle;
    FRDGBufferHandle FrameOverrideBufferHandle;
};
