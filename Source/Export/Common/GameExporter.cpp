#include "GameExporter.h"
#include "WindowsGameExporter.h"
#include "AndroidGameExporter.h"
#include "WebGameExporter.h"

FGameExporterRegistry::FGameExporterRegistry()
{
    RegisterExporter(std::make_unique<FWindowsGameExporter>());
    RegisterExporter(std::make_unique<FAndroidGameExporter>());
    RegisterExporter(std::make_unique<FWebGameExporter>());
}

FGameExporterRegistry& FGameExporterRegistry::Get()
{
    static FGameExporterRegistry Instance;
    return Instance;
}

void FGameExporterRegistry::RegisterExporter(TUniquePtr<IGameExporter> Exporter)
{
    if (!Exporter) return;
    Exporters.push_back(std::move(Exporter));
}

IGameExporter* FGameExporterRegistry::GetExporter(EExportPlatform Platform) const
{
    for (const auto& E : Exporters)
    {
        if (E && E->GetPlatform() == Platform)
        {
            return E.get();
        }
    }
    return nullptr;
}

TArray<EExportPlatform> FGameExporterRegistry::GetRegisteredPlatforms() const
{
    TArray<EExportPlatform> Out;
    for (const auto& E : Exporters)
    {
        if (E) Out.push_back(E->GetPlatform());
    }
    return Out;
}

FExportResult FGameExporterRegistry::Export(const FGameExportConfig& Config, FExportProgress* Progress) const
{
    if (Progress)
    {
        Progress->bRunning.store(true);
        Progress->bFinished.store(false);
        Progress->bSucceeded.store(false);
    }

    FExportResult Res;
    IGameExporter* Exporter = GetExporter(Config.Platform);
    if (!Exporter)
    {
        Res.ErrorMessage = "未找到目标平台的导出器。";
    }
    else
    {
        Res = Exporter->Export(Config, Progress);
    }

    if (Progress)
    {
        Progress->Fraction.store(Res.bSuccess ? 1.0f : Progress->Fraction.load());
        Progress->bSucceeded.store(Res.bSuccess);
        Progress->bRunning.store(false);
        Progress->bFinished.store(true);
        Progress->SetStage(Progress->Fraction.load(), Res.bSuccess ? Res.Summary : ("导出失败: " + Res.ErrorMessage));
    }
    return Res;
}
