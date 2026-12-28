#include "Engine.h"

namespace
{
    FEngineInitParams ParseCLI(int Argc, char** Argv)
    {
        FEngineInitParams P;
        P.WindowTitle = "UnicornEngine Game (M4)";
        for (int i = 1; i < Argc; ++i)
        {
            if (std::strcmp(Argv[i], "--camera-sweep") == 0) { P.bCameraSweep = true; continue; }
            if (std::strcmp(Argv[i], "--play-sequence") == 0) { P.bPlaySequence = true; continue; }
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
    UGameEngine Engine;
    return Engine.Run(ParseCLI(Argc, Argv));
}
