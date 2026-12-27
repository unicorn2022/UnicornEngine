#pragma once

#include "AssetImporter.h"

// Binary archive for per-model cooked .uasset serialization (v2: Meshlet cluster draw indices + content hash validation)
class FAssetArchive
{
public:
    static constexpr uint32 Magic = 0x54534155; // 'UAST'
    static constexpr uint32 Version = 5;

    static uint64 ComputeSourceModelHash(const FString& SourceModelPath);
    static uint64 ComputeImportOptionsHash(const FAssetImportOptions& Options);
    static FString GetModelCachePath(const FString& SourceModelPath, const FString& CacheDirOverride = "");

    static bool SaveStaticMesh(const UStaticMesh& Mesh, const FString& FilePath, uint64 SourceHash = 0, uint64 OptionsHash = 0);
    static TSharedPtr<UStaticMesh> LoadStaticMesh(const FString& FilePath, uint64 ExpectedSourceHash = 0, uint64 ExpectedOptionsHash = 0);

    // One-stop per-model cache loader: hits <CacheDir>/<Stem>_<PathHash>.uasset (scene Cache/Assets/ when provided,
    // otherwise engine cache/Assets/) when source & options match, otherwise imports via Assimp, expands Meshlets, and caches.
    static TSharedPtr<UStaticMesh> LoadOrCookStaticMesh(
        const FString& SourceModelPath,
        const FAssetImportOptions& Options = {},
        const FString& CacheDirOverride = "");
};
