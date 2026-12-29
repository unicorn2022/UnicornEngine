#include "WindowsGameExporter.h"
#include "AssetCooker.h"
#include "GameManifest.h"
#include "Misc/Paths.h"
#include "ShaderCompiler.h"
#include <filesystem>

namespace fs = std::filesystem;

namespace
{
    fs::path FindGameExecutable()
    {
        std::error_code Ec;
        const fs::path ExeDir(FPaths::GetExecutableDir());
        const fs::path Candidates[] = {
            ExeDir / "UnicornGame.exe",
            fs::path(FPaths::ProjectDir()) / "build-vs" / "bin" / "RelWithDebInfo" / "UnicornGame.exe",
            fs::path(FPaths::ProjectDir()) / "build-vs" / "bin" / "Release" / "UnicornGame.exe",
            fs::path(FPaths::ProjectDir()) / "build-vs" / "bin" / "Debug" / "UnicornGame.exe",
            fs::path(FPaths::ProjectDir()) / "build" / "bin" / "UnicornGame.exe"
        };
        for (const auto& P : Candidates)
        {
            if (fs::exists(P, Ec)) return P;
        }
        return {};
    }
}

FExportResult FWindowsGameExporter::Export(const FGameExportConfig& Config, FExportProgress* Progress)
{
    FExportResult Res;
    std::error_code Ec;

    const FString SafeName = Config.GameName.empty() ? "UnicornDemo" : Config.GameName;
    const fs::path OutRoot = fs::path(Config.OutputDir) / SafeName;
    fs::create_directories(OutRoot, Ec);
    if (Ec)
    {
        Res.ErrorMessage = "无法创建输出目录: " + OutRoot.generic_string();
        return Res;
    }

    if (Progress) Progress->SetStage(0.08f, "正在定位 UnicornGame.exe 与运行时依赖...");
    const fs::path GameExe = FindGameExecutable();
    if (GameExe.empty())
    {
        Res.ErrorMessage = "未找到已编译的 UnicornGame.exe，请先构建 RelWithDebInfo/Release。";
        return Res;
    }

    const fs::path DstExe = OutRoot / (SafeName + ".exe");
    fs::copy_file(GameExe, DstExe, fs::copy_options::overwrite_existing, Ec);
    if (Ec)
    {
        Res.ErrorMessage = "复制可执行文件失败: " + DstExe.generic_string();
        return Res;
    }
    ++Res.CopiedFiles;

    // Copy runtime DLLs placed beside UnicornGame.exe
    const fs::path BinDir = GameExe.parent_path();
    const char* RuntimeDlls[] = { "SDL2.dll", "dxcompiler.dll", "nvngx_dlss.dll", "nvngx_dlssd.dll" };
    for (const char* DllName : RuntimeDlls)
    {
        const fs::path SrcDll = BinDir / DllName;
        if (fs::exists(SrcDll, Ec))
        {
            fs::copy_file(SrcDll, OutRoot / DllName, fs::copy_options::overwrite_existing, Ec);
            if (!Ec) ++Res.CopiedFiles;
        }
    }

    if (!Config.IconPath.empty() && fs::exists(fs::path(Config.IconPath), Ec))
    {
        fs::copy_file(fs::path(Config.IconPath), OutRoot / "AppIcon.ico", fs::copy_options::overwrite_existing, Ec);
        if (!Ec) ++Res.CopiedFiles;
    }

    if (Progress && Progress->bCancelRequested.load())
    {
        Res.ErrorMessage = "用户取消了导出。";
        return Res;
    }

    // Cook Content/ + target .uscene
    const FCookResult Cook = FAssetCooker::CookScenePackage(Config, OutRoot.generic_string(), Progress);
    if (!Cook.bSuccess)
    {
        Res.ErrorMessage = Cook.ErrorMessage;
        return Res;
    }
    Res.CopiedFiles += Cook.CopiedFiles;

    // Export offline precompiled SPIR-V shaders (zero Vulkan SDK / DXC dependency at runtime)
    if (Config.bIncludePrecompiledShaders)
    {
        if (Progress) Progress->SetStage(0.70f, "正在打包离线预编译 SPIR-V Shader...");
        const fs::path CompiledDir = OutRoot / "Shaders" / "Compiled";
        Res.CopiedShaders = FShaderCompilerManager::Get().ExportCachedSpirvToDir(CompiledDir.generic_string());
    }

    // Emit GameManifest.json
    if (Progress) Progress->SetStage(0.90f, "正在写入 GameManifest.json...");
    FGameManifest Manifest;
    Manifest.GameName = SafeName;
    Manifest.DefaultScene = Cook.PackagedSceneRelPath;
    Manifest.WindowTitle = SafeName;
    Manifest.RenderGraph = "Content/Engine/RenderGraphs/Default.ugraph";
    Manifest.Platform = "windows";
    Manifest.QualityPreset = ExportQualityToString(Config.QualityPreset);
    Manifest.Width = std::max(320u, Config.Width);
    Manifest.Height = std::max(240u, Config.Height);
    Manifest.bEnableDLSS = (UNICORN_ENABLE_DLSS != 0);
    Manifest.bEnableRayQuery = true;

    if (!Manifest.SaveToFile((OutRoot / "GameManifest.json").generic_string()))
    {
        Res.ErrorMessage = "写入 GameManifest.json 失败。";
        return Res;
    }
    ++Res.CopiedFiles;

    Res.bSuccess = true;
    Res.OutputPath = DstExe.generic_string();
    Res.Summary = "Windows 独立包导出完成: " + DstExe.generic_string()
                + " (文件=" + std::to_string(Res.CopiedFiles)
                + ", 预编译Shader=" + std::to_string(Res.CopiedShaders) + ")";
    return Res;
}
