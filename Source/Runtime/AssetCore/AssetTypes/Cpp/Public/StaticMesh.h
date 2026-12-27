#pragma once

#include "CoreMinimal.h"
#include "Math/UnicornMath.h"
#include "RHIResources.h"

struct FStaticMeshVertex
{
    float Position[3]{};
    float Normal[3]{};
    float Tangent[4]{ 1.0f, 0.0f, 0.0f, 1.0f }; // XYZ tangent + W handedness
    float UV[2]{};
};

// Matches GPU-Driven Meshlet spec in docs (<= 64 vertices, <= 124 triangles)
struct FMeshlet
{
    uint32 VertexOffset = 0;
    uint32 TriangleOffset = 0;
    uint32 VertexCount = 0;
    uint32 TriangleCount = 0;
    float BoundsCenter[3]{};
    float BoundsRadius = 0.0f;
    float ConeApex[3]{};
    float ConeAxis[3]{};
    float ConeCutoff = 0.0f;
};

struct FStaticMeshSection
{
    uint32 MaterialIndex = 0;
    uint32 FirstIndex = 0;
    uint32 IndexCount = 0;
};

struct FStaticMeshLOD
{
    TArray<FStaticMeshVertex> Vertices;
    TArray<uint32> Indices;
    TArray<FStaticMeshSection> Sections;

    // GPU-Driven meshlet acceleration data (generated at import time via meshoptimizer)
    TArray<FMeshlet> Meshlets;
    TArray<uint32> MeshletVertices;
    TArray<uint8> MeshletTriangles;
};

struct FMaterialAssetData
{
    FString Name = "DefaultMaterial";
    float BaseColor[4]{ 0.78f, 0.78f, 0.80f, 1.0f };
    float Metallic = 0.0f;
    float Roughness = 0.55f;
    FString AlbedoTexturePath;
};

struct FStaticMeshRenderData
{
    TArray<FStaticMeshLOD> LODs;
    TArray<FMaterialAssetData> Materials;
    FBox LocalBounds;
};

class UStaticMesh
{
public:
    FString Name;
    FString SourcePath;
    FStaticMeshRenderData RenderData;

    // Runtime GPU handles (created lazily on demand via UploadToGPU)
    FRHIBufferRef VertexBuffer;
    FRHIBufferRef IndexBuffer;
    TArray<FRHITextureRef> MaterialAlbedoTextures;

    bool IsValid() const { return !RenderData.LODs.empty() && !RenderData.LODs[0].Vertices.empty(); }
    void UploadToGPU(class FDynamicRHI& RHI);
};

class UTexture2D
{
public:
    uint32 Width = 0;
    uint32 Height = 0;
    TArray<uint8> PixelsRGBA8;
    bool bSRGB = true;
    FRHITextureRef RHIResource;
};
