#pragma once

#include "GameExportTypes.h"

class IGameExporter
{
public:
    virtual ~IGameExporter() = default;
    virtual EExportPlatform GetPlatform() const = 0;
    virtual FString GetDisplayName() const = 0;
    virtual FExportResult Export(const FGameExportConfig& Config, FExportProgress* Progress = nullptr) = 0;
};

class FGameExporterRegistry
{
public:
    static FGameExporterRegistry& Get();

    void RegisterExporter(TUniquePtr<IGameExporter> Exporter);
    IGameExporter* GetExporter(EExportPlatform Platform) const;
    TArray<EExportPlatform> GetRegisteredPlatforms() const;

    FExportResult Export(const FGameExportConfig& Config, FExportProgress* Progress = nullptr) const;

private:
    FGameExporterRegistry();
    TArray<TUniquePtr<IGameExporter>> Exporters;
};
