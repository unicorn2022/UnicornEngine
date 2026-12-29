#pragma once

#include "CoreMinimal.h"
#include <atomic>
#include <mutex>

enum class EExportPlatform : uint8
{
    Windows = 0,
    Android,
    Web
};

enum class EExportQualityPreset : uint8
{
    Low = 0,
    Medium,
    High
};

inline const char* ExportPlatformToString(EExportPlatform P)
{
    switch (P)
    {
    case EExportPlatform::Windows: return "windows";
    case EExportPlatform::Android: return "android";
    case EExportPlatform::Web:     return "web";
    default:                       return "windows";
    }
}

inline const char* ExportPlatformDisplayName(EExportPlatform P)
{
    switch (P)
    {
    case EExportPlatform::Windows: return "Windows (.exe 独立包)";
    case EExportPlatform::Android: return "Android (Gradle/NDK 工程模板 [未实现 APK])";
    case EExportPlatform::Web:     return "Web (静态网格 WebGPU 预览页 [非 WASM])";
    default:                       return "Windows (.exe 独立包)";
    }
}

inline const char* ExportQualityToString(EExportQualityPreset Q)
{
    switch (Q)
    {
    case EExportQualityPreset::Low:    return "low";
    case EExportQualityPreset::Medium: return "medium";
    case EExportQualityPreset::High:   return "high";
    default:                           return "high";
    }
}

struct FGameExportConfig
{
    EExportPlatform Platform = EExportPlatform::Windows;
    EExportQualityPreset QualityPreset = EExportQualityPreset::High;
    FString GameName = "UnicornDemo";
    FString OutputDir;
    FString ScenePath;      // e.g. "Content/Scenes/CornellBox/CornellBox.uscene"
    FString IconPath;       // Optional .ico path (Windows)
    uint32 Width = 1280;
    uint32 Height = 720;
    bool bIncludePrecompiledShaders = true;
    bool bRunPlatformToolchain = true; // Run gradlew / emcmake when available
};

struct FExportProgress
{
    std::atomic<float> Fraction{ 0.0f };
    std::atomic<bool> bCancelRequested{ false };
    std::atomic<bool> bRunning{ false };
    std::atomic<bool> bFinished{ false };
    std::atomic<bool> bSucceeded{ false };
    mutable std::mutex TextMutex;
    FString StageText;
    TArray<FString> Logs;

    void Reset()
    {
        Fraction.store(0.0f);
        bCancelRequested.store(false);
        bRunning.store(false);
        bFinished.store(false);
        bSucceeded.store(false);
        std::lock_guard<std::mutex> Lock(TextMutex);
        StageText.clear();
        Logs.clear();
    }

    void SetStage(float InFraction, const FString& InStage)
    {
        Fraction.store(std::clamp(InFraction, 0.0f, 1.0f));
        std::lock_guard<std::mutex> Lock(TextMutex);
        StageText = InStage;
        Logs.push_back(InStage);
    }

    FString GetStage() const
    {
        std::lock_guard<std::mutex> Lock(TextMutex);
        return StageText;
    }

    TArray<FString> GetLogsSnapshot() const
    {
        std::lock_guard<std::mutex> Lock(TextMutex);
        return Logs;
    }
};

struct FExportResult
{
    bool bSuccess = false;
    FString OutputPath;
    FString Summary;
    FString ErrorMessage;
    uint32 CopiedFiles = 0;
    uint32 CopiedShaders = 0;
};
