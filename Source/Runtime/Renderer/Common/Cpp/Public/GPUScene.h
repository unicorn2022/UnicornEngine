#pragma once

#include "Scene.h"

// 160 bytes, 16-byte aligned GPU instance record matching HLSL scalar layout
struct FGPUSceneInstance
{
    float WorldMatrix[16]{};        // 64B
    float PrevWorldMatrix[16]{};    // 64B
    float WorldBoundsSphere[4]{};   // 16B (xyz=center cm, w=radius cm)
    uint32 BaseVertex = 0;          //  4B
    uint32 FirstIndex = 0;          //  4B
    uint32 IndexCount = 0;          //  4B
    uint32 MaterialIndex = 0;       //  4B
};
static_assert(sizeof(FGPUSceneInstance) == 160, "FGPUSceneInstance must be 160 bytes");

// 32 bytes GPU material record matching HLSL scalar layout
struct FGPUMaterialData
{
    float BaseColor[4]{ 0.78f, 0.78f, 0.80f, 1.0f }; // 16B
    float Metallic = 0.0f;                           //  4B
    float Roughness = 0.55f;                         //  4B
    float ShadingModelId = 1.0f / 255.0f;            //  4B
    uint32 AlbedoTexIdx = UINT32_MAX;                //  4B
};
static_assert(sizeof(FGPUMaterialData) == 32, "FGPUMaterialData must be 32 bytes");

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

// Unified GPU scene buffer pool enabling O(1) CPU submission & GPU-Driven visibility
class FGPUScene
{
public:
    void UploadFromScene(FDynamicRHI& RHI, const FScene& Scene);
    void Shutdown();

    bool IsValid() const { return InstanceCount > 0 && InstanceBuffer && VertexPoolBuffer && IndexPoolBuffer && MaterialBuffer; }
    uint32 GetInstanceCount() const { return InstanceCount; }
    uint64 GetGpuPersistentBytes() const { return GpuPersistentBytes; }

    FRHIBufferRef InstanceBuffer;
    FRHIBufferRef MaterialBuffer;
    FRHIBufferRef VertexPoolBuffer;
    FRHIBufferRef IndexPoolBuffer;

private:
    uint32 InstanceCount = 0;
    uint64 GpuPersistentBytes = 0;
};
