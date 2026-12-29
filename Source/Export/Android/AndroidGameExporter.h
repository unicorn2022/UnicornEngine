#pragma once

#include "GameExporter.h"

class FAndroidGameExporter final : public IGameExporter
{
public:
    EExportPlatform GetPlatform() const override { return EExportPlatform::Android; }
    FString GetDisplayName() const override { return "Android (Gradle/NDK 工程模板 [未实现 APK])"; }
    FExportResult Export(const FGameExportConfig& Config, FExportProgress* Progress = nullptr) override;
};
