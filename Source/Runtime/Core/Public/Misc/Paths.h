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

    static FString CacheDir()
    {
        return ProjectDir() + "/cache";
    }

    // Cooked binary asset cache (.uasset)
    static FString AssetCacheDir()
    {
        return CacheDir() + "/Assets";
    }

    // Compiled shader / SPIR-V permutation cache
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
