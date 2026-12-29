#include "Engine.h"
#include "GPUDrivenVisibilityPass.h"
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

    FEngineInitParams ParseCLI(int Argc, char** Argv)
    {
        FEngineInitParams P;
        P.WindowTitle = "UnicornEngine Game (M4)";
        for (int i = 1; i < Argc; ++i)
        {
            if (std::strcmp(Argv[i], "--camera-sweep") == 0) { P.bCameraSweep = true; continue; }
            if (std::strcmp(Argv[i], "--play-sequence") == 0) { P.bPlaySequence = true; continue; }
            if (std::strcmp(Argv[i], "--stress-hot-switch") == 0) { P.bStressHotSwitch = true; continue; }
            if (std::strcmp(Argv[i], "--pie") == 0)
            {
                P.bPIEMode = true;
                P.WindowTitle = "UnicornEngine [PIE] | 右键+WASD漫游 | 空格:序列 | F1/F2/F3:待机/行走/奔跑 | F4:切换模式 | ESC:退出";
                continue;
            }
            if (i + 1 >= Argc) break;
            if (std::strcmp(Argv[i], "--smoke-frames") == 0) P.SmokeFrames = static_cast<uint32>(std::max(1, std::atoi(Argv[++i])));
            else if (std::strcmp(Argv[i], "--scene") == 0) P.ScenePath = Argv[++i];
            else if (std::strcmp(Argv[i], "--save-scene") == 0) P.ExportScenePath = Argv[++i];
            else if (std::strcmp(Argv[i], "--model") == 0) P.ModelPath = Argv[++i];
            else if (std::strcmp(Argv[i], "--visibility") == 0) P.VisibilityOverride = Argv[++i];
            else if (std::strcmp(Argv[i], "--lighting") == 0) P.LightingOverride = Argv[++i];
            else if (std::strcmp(Argv[i], "--gi") == 0) P.GIOverride = Argv[++i];
            else if (std::strcmp(Argv[i], "--denoiser") == 0) P.DenoiserOverride = Argv[++i];
            else if (std::strcmp(Argv[i], "--taa") == 0) P.TAAOverride = Argv[++i];
            else if (std::strcmp(Argv[i], "--dlss-quality") == 0) P.DLSSQualityOverride = Argv[++i];
            else if (std::strcmp(Argv[i], "--rdg-aliasing") == 0) P.RDGAliasingOverride = Argv[++i];
            else if (std::strcmp(Argv[i], "--shadow-cull-mode") == 0) P.ShadowCullModeOverride = Argv[++i];
            else if (std::strcmp(Argv[i], "--pipeline") == 0) P.PipelineModeOverride = Argv[++i];
            else if (std::strcmp(Argv[i], "--pt-core") == 0) P.PTCoreOverride = Argv[++i];
            else if (std::strcmp(Argv[i], "--pt-accum") == 0) P.PTAccumOverride = Argv[++i];
            else if (std::strcmp(Argv[i], "--pt-spp") == 0) P.PTSPP = static_cast<uint32>(std::clamp(std::atoi(Argv[++i]), 1, 16));
            else if (std::strcmp(Argv[i], "--pt-bounces") == 0) P.PTBounces = static_cast<uint32>(std::clamp(std::atoi(Argv[++i]), 1, 16));
            else if (std::strcmp(Argv[i], "--pt-accum-frames") == 0) P.PTAccumFrames = static_cast<uint32>(std::max(1, std::atoi(Argv[++i])));
            else if (std::strcmp(Argv[i], "--no-mesh-shader") == 0) FGPUDrivenVisibilityPass::GForceDisableMeshShader = true;
            else if (std::strcmp(Argv[i], "--camera-preset") == 0) P.CameraPreset = std::atoi(Argv[++i]);
            else if (std::strcmp(Argv[i], "--dump-frame") == 0) P.DumpFramePath = Argv[++i];
            else if (std::strcmp(Argv[i], "--width") == 0) P.InitialW = static_cast<uint32>(std::max(64, std::atoi(Argv[++i])));
            else if (std::strcmp(Argv[i], "--height") == 0) P.InitialH = static_cast<uint32>(std::max(64, std::atoi(Argv[++i])));
            else if (std::strcmp(Argv[i], "--instances") == 0) P.InstanceCount = static_cast<uint32>(std::max(1, std::atoi(Argv[++i])));
            else if (std::strcmp(Argv[i], "--lights") == 0) P.LightCount = static_cast<uint32>(std::clamp(std::atoi(Argv[++i]), 0, 1024));
            else if (std::strcmp(Argv[i], "--point-shadows") == 0) P.PointShadowCount = static_cast<uint32>(std::clamp(std::atoi(Argv[++i]), 0, 8));
        }
        return P;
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
    return Engine.Run(ParseCLI(Argc, Argv));
}
