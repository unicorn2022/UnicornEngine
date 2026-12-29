#pragma once

#include "GameExporter.h"

class FWebGameExporter final : public IGameExporter
{
public:
    EExportPlatform GetPlatform() const override { return EExportPlatform::Web; }
    FString GetDisplayName() const override { return "Web (WASM + WebGPU)"; }
    FExportResult Export(const FGameExportConfig& Config, FExportProgress* Progress = nullptr) override;
};
