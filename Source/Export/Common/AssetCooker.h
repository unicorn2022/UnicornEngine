#pragma once

#include "GameExportTypes.h"

struct FCookResult
{
    bool bSuccess = false;
    FString PackagedSceneRelPath;
    uint32 CopiedFiles = 0;
    FString ErrorMessage;
};

// Packages required engine assets, target .uscene directory, and platform-adapted RenderGraph.
class FAssetCooker
{
public:
    static FCookResult CookScenePackage(
        const FGameExportConfig& Config,
        const FString& PackageRootDir,
        FExportProgress* Progress = nullptr);

    static bool WritePlatformRenderGraph(
        EExportPlatform Platform,
        const FString& GraphFilePath);
};
