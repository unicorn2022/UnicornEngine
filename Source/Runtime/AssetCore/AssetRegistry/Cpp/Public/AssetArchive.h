#pragma once

#include "StaticMesh.h"

// Minimal binary archive for cooked .uasset serialization
class FAssetArchive
{
public:
    static constexpr uint32 Magic = 0x54534155; // 'UAST'
    static constexpr uint32 Version = 1;

    static bool SaveStaticMesh(const UStaticMesh& Mesh, const FString& FilePath);
    static TSharedPtr<UStaticMesh> LoadStaticMesh(const FString& FilePath);
};
