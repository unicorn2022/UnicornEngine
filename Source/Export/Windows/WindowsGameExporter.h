#pragma once

#include "GameExporter.h"

class FWindowsGameExporter final : public IGameExporter
{
public:
    EExportPlatform GetPlatform() const override { return EExportPlatform::Windows; }
    FString GetDisplayName() const override { return "Windows (.exe)"; }
    FExportResult Export(const FGameExportConfig& Config, FExportProgress* Progress = nullptr) override;
};
