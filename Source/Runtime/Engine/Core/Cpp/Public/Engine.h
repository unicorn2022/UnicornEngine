#pragma once

#include "CoreMinimal.h"
#include "VulkanDynamicRHI.h"
#include "RenderingThread.h"
#include "RDGBuilder.h"
#include "GPUScene.h"
#include "World.h"
#include "RenderPipeline.h"
#include "GameMode.h"

#include <memory>
#include <vector>

struct SDL_Window;

struct FSceneBgmStatus
{
    bool bHasBgm = false;
    bool bReady = false;
    bool bPlaying = false;
    FString TrackName;
    float CurrentTimeSec = 0.0f;
    float DurationSec = 0.0f;
    const std::vector<float>* WaveformPeaks = nullptr; // 512 bins in [0, 1]
};

struct FEngineInitParams
{
    FString ScenePath;
    FString ExportScenePath;
    FString ModelPath;
    FString VisibilityOverride; // "", "forward", "gpudriven"
    FString LightingOverride;   // "", "standard", "clustered"
    FString GIOverride;         // "", "off", "ssgi", "ddgi", "hybrid", "restir"
    FString GIResScaleOverride; // "", "auto", "half", "third", "quarter", "full"
    FString DenoiserOverride;   // "", "off", "svgf", "relax", "bilateral", "dlrr"
    FString TAAOverride;        // "", "on", "off", "dlss"
    FString DLSSQualityOverride;// "", "dlaa", "quality", "balanced", "performance", "ultraperformance"
    FString RDGAliasingOverride;// "", "on", "off"
    FString ShadowCullModeOverride; // "", "shared", "parallel", "legacy"
    FString PipelineModeOverride; // "", "raster", "pathtrace"
    FString PTCoreOverride;       // "", "unbiased", "direct"
    FString PTAccumOverride;      // "", "progressive", "off"
    FString PTDenoiserOverride;   // "", "svgf", "reblur", "on", "off"
    FString RenderGraphOverride;  // Optional .ugraph path override
    FString AutoExposureOverride; // "", "on", "off"
    FString BloomOverride;        // "", "spd", "off"
    FString SpecularOverride;     // "", "on", "off"
    float DoFApertureOverride = -1.0f;
    float DoFFocusOverride = -1.0f;
    uint32 PTSPP = 0;
    uint32 PTBounces = 0;
    uint32 PTAccumFrames = 0;
    FString DumpFramePath;      // Optional PNG output path for visual regression
    FString InspectPinOverride; // Optional published RDG pin preview override
    bool bHasCameraOverride = false;
    FVector CameraPosOverride = FVector::ZeroVector();
    float CameraYawOverride = 0.0f;
    float CameraPitchOverride = 0.0f;
    bool bHasCameraRotOverride = false;
    int32 CameraPreset = -1;    // Optional camera preset index (0..3)
    uint32 InstanceCount = 1;
    uint32 LightCount = 16;
    uint32 SmokeFrames = 0;
    FString WindowTitle = "UnicornEngine Game";
    uint32 InitialW = 1280;
    uint32 InitialH = 720;
    bool bStartMaximized = false;
    bool bFullscreenDesktop = false;
    bool bCameraSweep = false;
    bool bPlaySequence = false;
    bool bPIEMode = false;
    bool bStressHotSwitch = false;
    bool bNoMeshShader = false;
    bool bSkipSplash = false;
    FString ConnectHost;
    uint16 HostPort = 0;
    FString GameScreenOverride;
    uint32 PointShadowCount = 0;
};

class UEngine
{
public:
    struct FBgmPlaybackState;
    UEngine();
    virtual ~UEngine();

    static FEngineInitParams ParseCommandLine(int Argc, char** Argv, bool bIsEditor = false);
    int32 Run(const FEngineInitParams& Params);

    uint32 GetLastExecutedPasses() const { return LastExecutedPasses; }
    uint32 GetLastCulledPasses() const { return LastCulledPasses; }
    uint64 GetLastAliasedSavedBytes() const { return LastAliasedSavedBytes; }
    uint64 GetTransientPoolPeakBytes() const;
    float GetSmoothedFps() const { return SmoothedFps; }
    void SyncBgmWithActiveSequence(bool bUserScrubbed = false) { SyncSceneBGMWithSequence(ActiveWorld.get(), bUserScrubbed); }
    FSceneBgmStatus GetSceneBgmStatus() const;
    void RequestExit() { bRunning = false; }

protected:
    virtual bool OnPostInitialize() { return true; }
    virtual void OnPreShutdown() {}
    virtual bool HandleEvent(const union SDL_Event& Ev);
    virtual bool ShouldSuspendMainLoop() { return false; }
    virtual bool ShouldLoadDefaultScene() const { return true; }
    virtual void TickAndRenderFrame(float DeltaSec, float TimeSec, uint64 FrameIndex) = 0;
    virtual EPixelFormat GetPipelineOutputFormat() const;
    virtual FRHITextureRef GetDumpFrameTarget() const { return nullptr; }
    virtual void UpdateCameraInput(UWorld& World, float DeltaSec, bool bAllowWASD);
    float GetWindowDpiScale() const;

    static void ApplyWindowIcon(SDL_Window* Window);
    void ResetAllTransientPools();
    uint32 GetTransientTexturePoolEntryCount() const;
    uint32 GetTransientBufferPoolEntryCount() const;
    void UpdateSceneBGM(const UWorld* World);
    void StopSceneBGM();
    void SetSceneBgmSuspended(bool bSuspended);
    double GetSceneBgmTimeSeconds() const;
    double GetSceneBgmDurationSeconds() const;
    void SeekSceneBGM(double TimeSec);
    void SyncSceneBGMWithSequence(UWorld* World, bool bUserScrubbed = false);

    FEngineInitParams InitParams;
    SDL_Window* Window = nullptr;
    FVulkanDynamicRHI VulkanRHI;
    FGPUScene GPUScene;
    TSharedPtr<UWorld> ActiveWorld;
    FRenderPipeline Pipeline;
    FRDGTexturePool TransientPools[GMaxFramesInFlight];
    FRDGBufferPool TransientBufferPools[GMaxFramesInFlight];
    FFrameEndSync FrameEndSync;

    uint32 GTIdHash = 0;
    uint32 LastCulledPasses = 0;
    uint32 LastExecutedPasses = 0;
    uint64 LastAliasedSavedBytes = 0;
    float SmoothedFps = 60.0f;
    bool bLookingWithMouse = false;
    bool bRunning = true;
    FString ActiveBgmPath;
    std::unique_ptr<FBgmPlaybackState> BgmState;
    bool bAudioSubsystemReady = false;
    bool bBgmSuspended = false;
};

class UGameEngine : public UEngine
{
public:
    void SetGameMode(TUniquePtr<IGameMode> InGameMode);
    void UpdateSceneDrivenWindowTitle();

protected:
    bool ShouldLoadDefaultScene() const override;
    bool OnPostInitialize() override;
    void OnPreShutdown() override;
    bool HandleEvent(const union SDL_Event& Ev) override;
    void TickAndRenderFrame(float DeltaSec, float TimeSec, uint64 FrameIndex) override;
    EPixelFormat GetPipelineOutputFormat() const override;
    FRHITextureRef GetDumpFrameTarget() const override { return DumpTarget; }

private:
    FGameModeContext BuildGameModeContext();

    TUniquePtr<IGameMode> GameMode;
    FRHITextureRef DumpTarget;
    bool bDumpTargetInitialized = false;
};
