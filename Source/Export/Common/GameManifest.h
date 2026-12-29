#pragma once

#include "GameExportTypes.h"

struct FGameManifest
{
    uint32 ManifestVersion = 1;
    FString GameName = "UnicornDemo";
    FString DefaultScene = "Content/Scenes/CornellBox/CornellBox.uscene";
    FString WindowTitle = "UnicornDemo";
    FString RenderGraph = "Content/Engine/RenderGraphs/Default.ugraph";
    FString Platform = "windows";
    FString QualityPreset = "high";
    uint32 Width = 1280;
    uint32 Height = 720;
    bool bEnableDLSS = false;
    bool bEnableRayQuery = true;

    FString ToJson() const;
    bool FromJson(const FString& JsonText);
    bool SaveToFile(const FString& FilePath) const;
    bool LoadFromFile(const FString& FilePath);
};
