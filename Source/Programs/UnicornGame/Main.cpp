#include "Engine.h"

namespace
{
    FEngineInitParams ParseCLI(int Argc, char** Argv)
    {
        FEngineInitParams P;
        P.WindowTitle = "UnicornEngine Game (M4)";
        for (int i = 1; i + 1 < Argc; ++i)
        {
            if (std::strcmp(Argv[i], "--smoke-frames") == 0) P.SmokeFrames = static_cast<uint32>(std::max(1, std::atoi(Argv[i + 1])));
            else if (std::strcmp(Argv[i], "--model") == 0) P.ModelPath = Argv[i + 1];
            else if (std::strcmp(Argv[i], "--visibility") == 0) P.VisibilityOverride = Argv[i + 1];
            else if (std::strcmp(Argv[i], "--lighting") == 0) P.LightingOverride = Argv[i + 1];
            else if (std::strcmp(Argv[i], "--gi") == 0) P.GIOverride = Argv[i + 1];
            else if (std::strcmp(Argv[i], "--instances") == 0) P.InstanceCount = static_cast<uint32>(std::max(1, std::atoi(Argv[i + 1])));
            else if (std::strcmp(Argv[i], "--lights") == 0) P.LightCount = static_cast<uint32>(std::clamp(std::atoi(Argv[i + 1]), 0, 1024));
        }
        return P;
    }
}

int main(int Argc, char** Argv)
{
    UGameEngine Engine;
    return Engine.Run(ParseCLI(Argc, Argv));
}
