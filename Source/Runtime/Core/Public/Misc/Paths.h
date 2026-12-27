#pragma once

#include "CoreMinimal.h"

// Centralized UE-style path helpers. All runtime-generated caches live under <ProjectRoot>/cache/.
struct FPaths
{
    static FString ProjectDir()
    {
        return FString(UNICORN_SOURCE_DIR);
    }

    static FString ContentDir()
    {
        return ProjectDir() + "/Content";
    }

    static FString ScenesDir()
    {
        return ContentDir() + "/Scenes";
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
