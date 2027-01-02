#pragma once

#include "AssetImporter.h"

// Binary archive for per-model cooked .uasset serialization (v6: parallel full-file 4MB chunk hash + chunked save progress)
class FAssetArchive
{
public:
    static constexpr uint32 Magic = 0x54534155;     // 'UAST'
    static constexpr uint32 PageTailMagic = 0x50345A4Cu; // 'LZ4P'
    static constexpr uint32 Version = 14;
    static constexpr uint32 VirtualPageSizeBytes = 128u * 1024u;

    static uint64 ComputeSourceModelHash(const FString& SourceModelPath, FSceneImportProgress* Progress = nullptr);
    static uint64 ComputeImportOptionsHash(const FAssetImportOptions& Options);
    static FString GetModelCachePath(const FString& SourceModelPath, const FString& CacheDirOverride = "");

    static bool SaveStaticMesh(
        const UStaticMesh& Mesh,
        const FString& FilePath,
        uint64 SourceHash = 0,
        uint64 OptionsHash = 0,
        FSceneImportProgress* Progress = nullptr);
    static TSharedPtr<UStaticMesh> LoadStaticMesh(
        const FString& FilePath,
        uint64 ExpectedSourceHash = 0,
        uint64 ExpectedOptionsHash = 0);

    // Zero-Full-RAM Streaming Loader: reads only Materials, Skeleton, BVHNodes, pinned coarse Root clusters,
    // and the 128 KB LZ4 VirtualPages byte-offset directory (leaving fine LZ4 page blocks on disk for pread!)
    static TSharedPtr<UStaticMesh> LoadStaticMeshStreamingRootOnly(
        const FString& FilePath,
        uint64 ExpectedSourceHash = 0,
        uint64 ExpectedOptionsHash = 0);

    static bool ReadCompressedPageSlice(
        const FString& FilePath,
        uint64 FileByteOffset,
        uint32 CompressedBytes,
        TArray<uint8>& OutCompressed);

    // One-stop per-model cache loader: hits <CacheDir>/<Stem>_<PathHash>.uasset (scene Cache/Assets/ when provided,
    // otherwise engine cache/Assets/) when source & options match, otherwise imports (parallel OBJ or Assimp),
    // builds Meshlets/LODs, and caches.
    static TSharedPtr<UStaticMesh> LoadOrCookStaticMesh(
        const FString& SourceModelPath,
        const FAssetImportOptions& Options = {},
        const FString& CacheDirOverride = "");
};
