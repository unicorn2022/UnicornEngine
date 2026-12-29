#pragma once

#include "GameExporter.h"

class FAndroidGameExporter final : public IGameExporter
{
public:
    EExportPlatform GetPlatform() const override { return EExportPlatform::Android; }
    FString GetDisplayName() const override { return "Android (.apk)"; }
    FExportResult Export(const FGameExportConfig& Config, FExportProgress* Progress = nullptr) override;
};
