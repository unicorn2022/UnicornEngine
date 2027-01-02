#pragma once

#include "CoreMinimal.h"
#include "Math/UnicornMath.h"
#include "RHIResources.h"
#include "SkeletonAsset.h"
#include "SharedGpuTypes.h"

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

enum class EShadingModelID : uint8
{
    DefaultLit = 0,
    ClearCoat  = 1,
    Subsurface = 2,
    Unlit      = 3
};

enum class EMaterialBlendMode : uint8
{
    Opaque      = 0,
    Masked      = 1,
    Translucent = 2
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
    FString NormalTexturePath;
    FString EmissiveTexturePath;
    FString TransmissionTexturePath;
    FString ThicknessTexturePath;
    bool bAlphaMasked = false;
    bool bDoubleSided = false;
    float AlphaCutoff = 0.5f;

    // Extended glTF PBR shading model & volume/transmission properties (M11)
    EShadingModelID ShadingModel = EShadingModelID::DefaultLit;
    EMaterialBlendMode BlendMode = EMaterialBlendMode::Opaque;
    float TransmissionFactor = 0.0f;
    float IOR = 1.5f;
    float ThicknessFactor = 0.0f;
    float AttenuationDistance = 1.0f;
    float AttenuationColor[3]{ 1.0f, 1.0f, 1.0f };
    float ClearCoatFactor = 0.0f;
    float ClearCoatRoughness = 0.1f;

    bool IsTranslucent() const
    {
        return BlendMode == EMaterialBlendMode::Translucent || TransmissionFactor > 0.01f;
    }
};

struct FNaniteCompressedPageMeta
{
    uint32 ClusterOffset     = 0;
    uint32 ClusterCount      = 0;
    uint32 UncompressedBytes = 0;
    uint32 CompressedBytes   = 0;
    uint64 FileByteOffset    = 0; // Exact byte offset inside cooked .uasset LZ4 tail section for pread()
    uint32 bRootPinned       = 0; // 1 = Root/Coarse page kept resident, 0 = Fine page lazy-streamed on demand
    uint32 Pad0              = 0;
};
static_assert(sizeof(FNaniteCompressedPageMeta) == 32, "FNaniteCompressedPageMeta must be 32 bytes");

struct FClusterDAGData
{
    TArray<FMeshlet> Clusters;                  // Level 0 clusters first, then Level 1..Root
    TArray<FGPUClusterLODInfo> ClusterLODInfos; // 1:1 parallel with Clusters
    TArray<uint32> ClusterDrawIndices;          // Flat vertex index stream (into LODs[0].Vertices)
    TArray<FGPUBVHNode> BVHNodes;               // Flat 4-ary BVH tree (Root always at index 0)
    TArray<FNaniteCompressedPageMeta> VirtualPages; // Optional pre-sliced 128 KB LZ4 page metadata
    uint32 Level0ClusterCount = 0;
    uint32 MaxLODLevel = 0;

    bool IsValid() const { return !Clusters.empty() && !BVHNodes.empty(); }
};

struct FStaticMeshRenderData
{
    TArray<FStaticMeshLOD> LODs;
    TArray<FMaterialAssetData> Materials;
    FBox LocalBounds;
    FSkeletonData Skeleton;
    FClusterDAGData ClusterDAG;
};

class UStaticMesh
{
public:
    FString Name;
    FString SourcePath;
    FString CookedArchivePath;
    FStaticMeshRenderData RenderData;

    // Runtime GPU handles (created lazily on demand via UploadToGPU)
    FRHIBufferRef VertexBuffer;
    FRHIBufferRef IndexBuffer;
    TArray<FRHITextureRef> MaterialAlbedoTextures;
    TArray<FRHITextureRef> MaterialMetallicRoughnessTextures;
    TArray<FRHITextureRef> MaterialNormalTextures;
    TArray<FRHITextureRef> MaterialEmissiveTextures;
    TArray<FRHITextureRef> MaterialThicknessTextures;

    // CPU pre-decoded texture cache (populated by background workers before GPU upload)
    TMap<FString, TSharedPtr<class UTexture2D>> PredecodedTextures;

    bool IsValid() const { return !RenderData.LODs.empty() && !RenderData.LODs[0].Vertices.empty(); }
    bool HasSkeleton() const { return RenderData.Skeleton.IsValid(); }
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
        uint32 LoadedNormal = 0;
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
