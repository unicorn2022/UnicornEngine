#pragma once

#include "Scene.h"
#include "SharedGpuTypes.h"

// Unified GPU scene pool: geometry & meshlet clusters are deduplicated per UStaticMesh asset;
// scene instances reference shared model clusters without duplicating mesh data.
// Also owns optional RayQuery BLAS/TLAS and a 32x16x32 surface voxel cache fallback for DDGI.
class FGPUScene
{
public:
    static constexpr uint32 VoxelGridDimX = 32;
    static constexpr uint32 VoxelGridDimY = 16;
    static constexpr uint32 VoxelGridDimZ = 32;

    void UploadFromScene(FDynamicRHI& RHI, const FScene& Scene);
    void SyncInstanceTransforms(class FRHICommandList& Cmd, const FScene& Scene);
    void Shutdown();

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
    uint32 GetEmissiveTriangleCount() const { return EmissiveTriangleCount; }

    uint32 GetInstanceCount() const { return InstanceCount; }
    uint32 GetUniqueModelCount() const { return UniqueModelCount; }
    uint32 GetUniqueMeshletCount() const { return UniqueMeshletCount; }
    uint32 GetTotalMeshletInstances() const { return MeshletInstanceCount; }
    uint64 GetGpuPersistentBytes() const { return GpuPersistentBytes; }

    FRHIBufferRef InstanceBuffer;
    FRHIBufferRef MeshletBuffer;
    FRHIBufferRef MeshletInstanceBuffer;
    FRHIBufferRef MaterialBuffer;
    FRHIBufferRef VertexPoolBuffer;
    FRHIBufferRef IndexPoolBuffer;

    // Hardware RayQuery lookup buffers & acceleration structures
    FRHIBufferRef RTIndexBuffer;
    FRHIBufferRef RTTriangleMaterialBuffer;
    FRHIBufferRef RTInstanceInfoBuffer;
    FRHIBufferRef EmissiveTriangleBuffer;
    TArray<FRHIAccelerationStructureRef> ModelBLASList;
    FRHIAccelerationStructureRef TLAS;

    // Software fallback: 32x16x32 surface voxel albedo cache (float4: rgb=avg albedo+emissive, a=occupancy)
    FRHIBufferRef VoxelGridBuffer;
    FVector VoxelBoundsMin = FVector(-1000.0f, -1000.0f, 0.0f);
    FVector VoxelBoundsMax = FVector(1000.0f, 1000.0f, 600.0f);
    bool bHasVoxelGridData = false;

private:
    uint32 InstanceCount = 0;
    uint32 UniqueModelCount = 0;
    uint32 UniqueMeshletCount = 0;
    uint32 MeshletInstanceCount = 0;
    uint32 EmissiveTriangleCount = 0;
    uint64 GpuPersistentBytes = 0;
    TArray<FGPUSceneInstance> CachedInstances;
    TArray<const FPrimitiveSceneProxy*> InstanceProxies;
    TArray<float> CachedLocalRadii;
    TArray<FVector> CachedLocalCenters;
};
