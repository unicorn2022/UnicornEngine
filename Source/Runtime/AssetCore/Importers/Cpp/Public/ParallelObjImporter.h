#pragma once

#include "AssetImporter.h"

// High-performance multi-threaded single-file Wavefront OBJ importer.
// Memory-maps the .obj file, splits it on newline boundaries across FTaskGraph workers,
// parses vertices/faces/materials with zero per-line heap allocation, merges by material
// bucket, deduplicates vertices, computes missing normals/tangents, and builds Meshlets/LODs.
// Automatically returns nullptr on unsupported free-form directives so FAssimpImporter can fall back.
class FParallelObjImporter final : public IAssetImporter
{
public:
    bool CanImport(FStringView FilePath) const override;
    TSharedPtr<UStaticMesh> ImportStaticMesh(const FString& FilePath, const FAssetImportOptions& Options = {}) override;
};
