#pragma once

#include "GameExporter.h"

class FWebGameExporter final : public IGameExporter
{
public:
    EExportPlatform GetPlatform() const override { return EExportPlatform::Web; }
    FString GetDisplayName() const override { return "Web (静态网格 WebGPU 预览页 [非 WASM])"; }
    FExportResult Export(const FGameExportConfig& Config, FExportProgress* Progress = nullptr) override;
};
