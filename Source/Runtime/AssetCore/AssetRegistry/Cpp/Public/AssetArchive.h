#pragma once

#include "AssetImporter.h"

// Binary archive for per-model cooked .uasset serialization (v2: Meshlet cluster draw indices + content hash validation)
class FAssetArchive
{
public:
    static constexpr uint32 Magic = 0x54534155; // 'UAST'
    static constexpr uint32 Version = 3;

    static uint64 ComputeSourceModelHash(const FString& SourceModelPath);
    static uint64 ComputeImportOptionsHash(const FAssetImportOptions& Options);
    static FString GetModelCachePath(const FString& SourceModelPath);

    static bool SaveStaticMesh(const UStaticMesh& Mesh, const FString& FilePath, uint64 SourceHash = 0, uint64 OptionsHash = 0);
    static TSharedPtr<UStaticMesh> LoadStaticMesh(const FString& FilePath, uint64 ExpectedSourceHash = 0, uint64 ExpectedOptionsHash = 0);

    // One-stop per-model cache loader: hits cache/Assets/<Stem>_<PathHash>.uasset when source & options match,
    // otherwise imports via Assimp, expands per-section Meshlet clusters, and saves the updated cache.
    static TSharedPtr<UStaticMesh> LoadOrCookStaticMesh(const FString& SourceModelPath, const FAssetImportOptions& Options = {});
};
