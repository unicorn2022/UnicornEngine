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

// 64-byte cache-line-aligned GPU-Driven Meshlet descriptor (<= 64 vertices, <= 124 triangles)
struct FMeshlet
{
    float BoundsCenter[3]{};    //  0..11
    float BoundsRadius = 0.0f;  // 12..15
    float ConeApex[3]{};        // 16..27
    float ConeCutoff = 1.0f;    // 28..31 (>= 1.0 disables backface cone culling)
    float ConeAxis[3]{};        // 32..43
    uint32 FirstDrawIndex = 0;  // 44..47 (offset into flat MeshletDrawIndices)
    uint32 VertexCount = 0;     // 48..51
    uint32 TriangleCount = 0;   // 52..55
    uint32 MaterialIndex = 0;   // 56..59
    uint32 Pad = 0;             // 60..63
};
static_assert(sizeof(FMeshlet) == 64, "FMeshlet must be 64 bytes!");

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

    // GPU-Driven meshlet acceleration data (generated per-model at import time via meshoptimizer)
    TArray<FMeshlet> Meshlets;
    TArray<uint32> MeshletVertices;
    TArray<uint8> MeshletTriangles;
    TArray<uint32> MeshletDrawIndices; // Flat vertex indices ordered by meshlet for indirect draw & Resolve
};

struct FMaterialAssetData
{
    FString Name = "DefaultMaterial";
    float BaseColor[4]{ 0.78f, 0.78f, 0.80f, 1.0f };
    float Metallic = 0.0f;
    float Roughness = 0.55f;
    float EmissiveColor[3]{ 0.0f, 0.0f, 0.0f };
    FString AlbedoTexturePath;
    FString OpacityTexturePath;
    FString MetallicRoughnessTexturePath;
    FString EmissiveTexturePath;
    bool bAlphaMasked = false;
    float AlphaCutoff = 0.5f;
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
    TArray<FRHITextureRef> MaterialMetallicRoughnessTextures;
    TArray<FRHITextureRef> MaterialEmissiveTextures;

    // CPU pre-decoded texture cache (populated by background workers before GPU upload)
    TMap<FString, TSharedPtr<class UTexture2D>> PredecodedTextures;

    bool IsValid() const { return !RenderData.LODs.empty() && !RenderData.LODs[0].Vertices.empty(); }
    void DecodeTexturesCPU(struct FSceneImportProgress* Progress = nullptr);
    void BeginGPUUpload(class FDynamicRHI& RHI, struct FSceneImportProgress* Progress = nullptr);
    bool StepGPUUpload(class FDynamicRHI& RHI, double BudgetMs, struct FSceneImportProgress* Progress = nullptr);
    void UploadToGPU(class FDynamicRHI& RHI, struct FSceneImportProgress* Progress = nullptr);

private:
    struct FGPUUploadJob
    {
        FString Key;
        FString Path;
        FString OpacityPath;
        bool bSRGB = true;
        bool bIsAlbedo = false;
    };

    struct FGPUUploadState
    {
        bool bActive = false;
        TArray<FGPUUploadJob> UniqueJobs;
        size_t NextJobIdx = 0;
        TMap<FString, FRHITextureRef> TexCache;
        uint32 LoadedAlbedo = 0;
        uint32 LoadedMR = 0;
        uint32 LoadedEmissive = 0;
    };

    FGPUUploadState GPUUploadState;
};

class UTexture2D
{
public:
    uint32 Width = 0;
    uint32 Height = 0;
    TArray<uint8> PixelsRGBA8;
    bool bSRGB = true;
    bool bHasAlphaTransparency = false;
    FRHITextureRef RHIResource;
};
