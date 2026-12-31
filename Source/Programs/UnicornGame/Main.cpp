#include "Engine.h"
#include "DefaultRuntimeGameMode.h"
#include "GameExporter.h"
#include "Misc/Paths.h"

namespace
{
    bool TryRunHeadlessExport(int Argc, char** Argv, int& OutExitCode)
    {
        FString PlatformStr;
        FString OutDir;
        FString ScenePath;
        FString GameName = "UnicornDemo";
        FString QualityStr = "high";
        FString IconPath;
        uint32 W = 1280, H = 720;

        for (int i = 1; i < Argc; ++i)
        {
            if (i + 1 >= Argc) break;
            if (std::strcmp(Argv[i], "--export-platform") == 0) PlatformStr = Argv[++i];
            else if (std::strcmp(Argv[i], "--out") == 0) OutDir = Argv[++i];
            else if (std::strcmp(Argv[i], "--scene") == 0) ScenePath = Argv[++i];
            else if (std::strcmp(Argv[i], "--game-name") == 0) GameName = Argv[++i];
            else if (std::strcmp(Argv[i], "--export-quality") == 0) QualityStr = Argv[++i];
            else if (std::strcmp(Argv[i], "--icon") == 0) IconPath = Argv[++i];
            else if (std::strcmp(Argv[i], "--width") == 0) W = static_cast<uint32>(std::max(320, std::atoi(Argv[++i])));
            else if (std::strcmp(Argv[i], "--height") == 0) H = static_cast<uint32>(std::max(240, std::atoi(Argv[++i])));
        }
        if (PlatformStr.empty())
        {
            return false;
        }

        FGameExportConfig Cfg;
        if (PlatformStr == "windows" || PlatformStr == "win") Cfg.Platform = EExportPlatform::Windows;
        else if (PlatformStr == "android" || PlatformStr == "apk") Cfg.Platform = EExportPlatform::Android;
        else if (PlatformStr == "web" || PlatformStr == "wasm") Cfg.Platform = EExportPlatform::Web;
        else
        {
            UNICORN_LOG(LogTemp, Error, "未知导出平台: %s（支持 windows | android(模板) | web(静态预览)）", PlatformStr.c_str());
            OutExitCode = 2;
            return true;
        }

        if (QualityStr == "low") Cfg.QualityPreset = EExportQualityPreset::Low;
        else if (QualityStr == "medium") Cfg.QualityPreset = EExportQualityPreset::Medium;
        else Cfg.QualityPreset = EExportQualityPreset::High;

        Cfg.OutputDir = OutDir.empty() ? (FPaths::ProjectDir() + "/Exports") : OutDir;
        Cfg.ScenePath = ScenePath;
        Cfg.GameName = GameName;
        Cfg.IconPath = IconPath;
        Cfg.Width = W;
        Cfg.Height = H;

        FExportProgress Progress;
        const FExportResult Res = FGameExporterRegistry::Get().Export(Cfg, &Progress);
        if (Res.bSuccess)
        {
            UNICORN_LOG(LogTemp, Display, "[Export PASS] %s", Res.Summary.c_str());
            OutExitCode = 0;
        }
        else
        {
            UNICORN_LOG(LogTemp, Error, "[Export FAIL] %s", Res.ErrorMessage.c_str());
            OutExitCode = 1;
        }
        return true;
    }

}

int main(int Argc, char** Argv)
{
    FPaths::InitializeRuntimeRoot();
    int ExportExitCode = 0;
    if (TryRunHeadlessExport(Argc, Argv, ExportExitCode))
    {
        return ExportExitCode;
    }
    UGameEngine Engine;
    Engine.SetGameMode(std::make_unique<FDefaultRuntimeGameMode>());
    return Engine.Run(UEngine::ParseCommandLine(Argc, Argv, /*bIsEditor=*/false));
}
