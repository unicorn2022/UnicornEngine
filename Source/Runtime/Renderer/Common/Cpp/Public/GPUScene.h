#pragma once

#include "Scene.h"

// 64 bytes GPU Meshlet cluster descriptor (deduplicated per unique UStaticMesh)
struct FGPUMeshlet
{
    float BoundsCenter[3]{};    //  0..11 (local space cm)
    float BoundsRadius = 0.0f;  // 12..15
    float ConeApex[3]{};        // 16..27 (local space cm)
    float ConeCutoff = 1.0f;    // 28..31 (>= 1.0 disables backface cone culling)
    float ConeAxis[3]{};        // 32..43 (local space unit axis)
    uint32 FirstDrawIndex = 0;  // 44..47 (global offset in IndexPoolBuffer)
    uint32 VertexCount = 0;     // 48..51
    uint32 TriangleCount = 0;   // 52..55
    uint32 MaterialIndex = 0;   // 56..59 (global offset in MaterialBuffer)
    uint32 Pad = 0;             // 60..63
};
static_assert(sizeof(FGPUMeshlet) == 64, "FGPUMeshlet must be 64 bytes");

// 160 bytes GPU scene instance record (one per visible FPrimitiveSceneProxy)
struct FGPUSceneInstance
{
    float WorldMatrix[16]{};        //   0..63
    float PrevWorldMatrix[16]{};    //  64..127
    float WorldBoundsSphere[4]{};   // 128..143 (xyz=center cm, w=radius cm)
    uint32 BaseVertex = 0;          // 144..147 (global offset in VertexPoolBuffer)
    uint32 MeshletOffset = 0;       // 148..151 (first global meshlet of this model)
    uint32 MeshletCount = 0;        // 152..155
    uint32 MaterialBase = 0;        // 156..159
};
static_assert(sizeof(FGPUSceneInstance) == 160, "FGPUSceneInstance must be 160 bytes");

// 8 bytes per-cluster work item dispatched in GPU-Driven culling (1 thread per meshlet instance)
struct FGPUMeshletInstance
{
    uint32 InstanceID = 0;
    uint32 GlobalMeshletID = 0;
};
static_assert(sizeof(FGPUMeshletInstance) == 8, "FGPUMeshletInstance must be 8 bytes");

// 48 bytes GPU material record matching HLSL scalar layout
struct FGPUMaterialData
{
    float BaseColor[3]{ 0.78f, 0.78f, 0.80f }; //  0..11
    uint32 Flags = 0;                          // 12..15 (bit0=bAlphaMasked, high16=Cutoff*65535)
    float Metallic = 0.0f;                     // 16..19
    float Roughness = 0.55f;                   // 20..23
    float ShadingModelId = 1.0f / 255.0f;      // 24..27
    uint32 PackTexIndices = 0xFFFFFFFFu;       // 28..31 (low16=Albedo, high16=MetallicRoughness)
    float EmissiveColor[3]{ 0.0f, 0.0f, 0.0f }; // 32..43 (linear HDR emissive)
    uint32 EmissiveTexIdx = 0xFFFFu;           // 44..47 (low16=Emissive texture Bindless index)
};
static_assert(sizeof(FGPUMaterialData) == 48, "FGPUMaterialData must be 48 bytes");

// 20 bytes matching VkDrawIndexedIndirectCommand
struct FGPUDrawIndexedIndirectCommand
{
    uint32 IndexCount = 0;
    uint32 InstanceCount = 0;
    uint32 FirstIndex = 0;
    int32 VertexOffset = 0;
    uint32 FirstInstance = 0;
};
static_assert(sizeof(FGPUDrawIndexedIndirectCommand) == 20, "FGPUDrawIndexedIndirectCommand must be 20 bytes");

// Unified GPU scene pool: geometry & meshlet clusters are deduplicated per UStaticMesh asset;
// scene instances reference shared model clusters without duplicating mesh data.
class FGPUScene
{
public:
    void UploadFromScene(FDynamicRHI& RHI, const FScene& Scene);
    void SyncInstanceTransforms(class FRHICommandList& Cmd, const FScene& Scene);
    void Shutdown();

    bool IsValid() const
    {
        return MeshletInstanceCount > 0 && InstanceBuffer && MeshletBuffer &&
               MeshletInstanceBuffer && VertexPoolBuffer && IndexPoolBuffer && MaterialBuffer;
    }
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

private:
    uint32 InstanceCount = 0;
    uint32 UniqueModelCount = 0;
    uint32 UniqueMeshletCount = 0;
    uint32 MeshletInstanceCount = 0;
    uint64 GpuPersistentBytes = 0;
    TArray<FGPUSceneInstance> CachedInstances;
    TArray<const FPrimitiveSceneProxy*> InstanceProxies;
    TArray<float> CachedLocalRadii;
    TArray<FVector> CachedLocalCenters;
};
