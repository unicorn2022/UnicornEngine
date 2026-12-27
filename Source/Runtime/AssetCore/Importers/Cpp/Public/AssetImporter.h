#pragma once

#include "StaticMesh.h"
#include "Logging/LogMacros.h"

DECLARE_LOG_CATEGORY_EXTERN(LogAssetCore, Log);

struct FAssetImportOptions
{
    bool bGenerateLODs = true;
    bool bBuildMeshlets = true;
    bool bConvertToUECoords = true; // Convert Y-Up meters -> UE Left-Handed Z-Up (1 unit = 1 cm)
    float UniformScale = 100.0f;    // Default: Assimp 1m -> Unicorn 100cm (set 1.0f if source already in cm)
};

class IAssetImporter
{
public:
    virtual ~IAssetImporter() = default;
    virtual bool CanImport(FStringView FilePath) const = 0;
    virtual TSharedPtr<UStaticMesh> ImportStaticMesh(const FString& FilePath, const FAssetImportOptions& Options = {}) = 0;
};

// Unified Assimp importer supporting OBJ, FBX, glTF/glb, Collada
class FAssimpImporter final : public IAssetImporter
{
public:
    bool CanImport(FStringView FilePath) const override;
    TSharedPtr<UStaticMesh> ImportStaticMesh(const FString& FilePath, const FAssetImportOptions& Options = {}) override;
};

class FTextureImporter
{
public:
    static TSharedPtr<UTexture2D> LoadTextureRGBA8(const FString& FilePath, bool bSRGB = true);
    static TSharedPtr<UTexture2D> CreateSolidColorTexture(uint8 R, uint8 G, uint8 B, uint8 A = 255, bool bSRGB = true);
};
