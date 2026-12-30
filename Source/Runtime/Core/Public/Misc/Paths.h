#pragma once

#include "CoreMinimal.h"
#include <filesystem>

#ifdef _WIN32
#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#include <windows.h>
#elif defined(__linux__)
#include <limits.h>
#include <unistd.h>
#endif

// Centralized UE-style path helpers. Supports both dev workspace (auto-discovered
// by walking up from executable dir for Content/ + Source/) and standalone packaged
// game builds (GameManifest.json beside the executable).
struct FPaths
{
    static FString GetExecutableDir()
    {
#ifdef _WIN32
        char Buf[MAX_PATH * 2]{};
        const DWORD Len = GetModuleFileNameA(nullptr, Buf, static_cast<DWORD>(sizeof(Buf)));
        if (Len > 0)
        {
            return std::filesystem::path(Buf).parent_path().generic_string();
        }
#elif defined(__linux__)
        char Buf[PATH_MAX]{};
        const ssize_t Len = readlink("/proc/self/exe", Buf, sizeof(Buf) - 1);
        if (Len > 0)
        {
            Buf[Len] = '\0';
            return std::filesystem::path(Buf).parent_path().generic_string();
        }
#endif
        std::error_code Ec;
        return std::filesystem::current_path(Ec).generic_string();
    }

    static bool& PackagedBuildFlagRef()
    {
        static bool bPackaged = false;
        return bPackaged;
    }

    static FString& RuntimeRootRef()
    {
        static FString Root = []() -> FString {
            const FString ExeDir = GetExecutableDir();
            std::error_code Ec;
            if (!ExeDir.empty() && std::filesystem::exists(std::filesystem::path(ExeDir) / "GameManifest.json", Ec))
            {
                PackagedBuildFlagRef() = true;
                return ExeDir;
            }
            if (!ExeDir.empty() &&
                std::filesystem::exists(std::filesystem::path(ExeDir) / "Content", Ec) &&
                !std::filesystem::exists(std::filesystem::path(ExeDir) / "Source", Ec))
            {
                PackagedBuildFlagRef() = true;
                return ExeDir;
            }
            // Walk up from executable dir (e.g. build-vs/bin/RelWithDebInfo -> repo root)
            std::filesystem::path Probe(ExeDir);
            for (int Depth = 0; Depth < 6 && !Probe.empty(); ++Depth)
            {
                if (std::filesystem::exists(Probe / "Content" / "Engine", Ec) &&
                    std::filesystem::exists(Probe / "Source", Ec))
                {
                    return Probe.generic_string();
                }
                const auto Parent = Probe.parent_path();
                if (Parent == Probe) break;
                Probe = Parent;
            }
            const auto Cwd = std::filesystem::current_path(Ec);
            if (!Cwd.empty() &&
                std::filesystem::exists(Cwd / "Content" / "Engine", Ec) &&
                std::filesystem::exists(Cwd / "Source", Ec))
            {
                return Cwd.generic_string();
            }
            if (!Cwd.empty() && std::filesystem::exists(Cwd / "Content" / "Engine", Ec))
            {
                return Cwd.generic_string();
            }
            return FString(".");
        }();
        return Root;
    }

    static void InitializeRuntimeRoot(const FString& ExplicitRoot = "")
    {
        if (!ExplicitRoot.empty())
        {
            RuntimeRootRef() = std::filesystem::path(ExplicitRoot).generic_string();
            std::error_code Ec;
            PackagedBuildFlagRef() = std::filesystem::exists(std::filesystem::path(ExplicitRoot) / "GameManifest.json", Ec);
            return;
        }
        (void)RuntimeRootRef();
    }

    static bool IsPackagedBuild()
    {
        (void)RuntimeRootRef();
        return PackagedBuildFlagRef();
    }

    static FString ProjectDir()
    {
        return RuntimeRootRef();
    }

    static FString GameManifestPath()
    {
        return ProjectDir() + "/GameManifest.json";
    }

    static FString ContentDir()
    {
        return ProjectDir() + "/Content";
    }

    static FString ScenesDir()
    {
        return ContentDir() + "/Scenes";
    }

    static FString GamesDir()
    {
        return ContentDir() + "/Games";
    }

    // Offline precompiled SPIR-V directory for standalone packaged builds
    static FString PrecompiledShadersDir()
    {
        return ProjectDir() + "/Shaders/Compiled";
    }

    static FString CacheDir()
    {
        return ProjectDir() + "/cache";
    }

    // Engine-wide fallback cooked binary asset cache (.uasset)
    static FString AssetCacheDir()
    {
        return CacheDir() + "/Assets";
    }

    // Scene-scoped cooked binary asset cache (<SceneDir>/Cache/Assets/)
    static FString SceneAssetCacheDir(const FString& SceneDir)
    {
        return SceneDir + "/Cache/Assets";
    }

    // Reserved scene-scoped custom material shader cache (<SceneDir>/Cache/Shaders/)
    static FString SceneShaderCacheDir(const FString& SceneDir)
    {
        return SceneDir + "/Cache/Shaders";
    }

    // Compiled engine shader / SPIR-V permutation cache (shared across scenes)
    static FString ShaderCacheDir()
    {
        return CacheDir() + "/Shaders";
    }

    // Vulkan PSO / Pipeline cache
    static FString PipelineCacheDir()
    {
        return CacheDir() + "/Pipelines";
    }
};
