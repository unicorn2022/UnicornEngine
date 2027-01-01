#pragma once

#include "Engine.h"
#include "EditorPanels.h"
#include "RenderGraphEditorPanel.h"
#include "SequencerPanel.h"
#include "AnimStateMachinePanel.h"
#include "GameExporter.h"

#include <chrono>
#include <thread>

struct VkDescriptorPool_T;
struct VkDescriptorSet_T;
struct VkSampler_T;

enum class EEditorRenderResolutionPreset : uint8
{
    FitViewport = 0,
    Res720P,
    Res1080P,
    Res2K,
    Res4K
};

class UEditorEngine final : public UEngine
{
public:
    UEditorEngine();
    ~UEditorEngine() override;

protected:
    bool OnPostInitialize() override;
    void OnPreShutdown() override;
    bool HandleEvent(const union SDL_Event& Ev) override;
    bool ShouldSuspendMainLoop() override;
    void TickAndRenderFrame(float DeltaSec, float TimeSec, uint64 FrameIndex) override;
    EPixelFormat GetPipelineOutputFormat() const override { return EPixelFormat::R8G8B8A8_SRGB; }
    FRHITextureRef GetDumpFrameTarget() const override { return (bDumpEditorUI && EditorCaptureRT) ? EditorCaptureRT : ViewportRT; }

private:
    bool InitImGui();
    void ShutdownImGui();
    void ApplyEditorTheme(float DpiScale);
    void RecreateViewportRT(uint32 NewW, uint32 NewH);
    void ReleaseViewportRT();
    void ClearPassSnapshots();
    void BuildEditorUI(float DeltaSec, const FSceneView& SceneView);
    void EnterPIE();
    void LaunchExternalGame(const FString& ExeName, const FString& ExtraArgs, const FString& DisplayName);
    void ExitPIE();
    void PollPIEProcess();
    void RestoreEditorAfterPIE();
    bool OpenSceneFile(const FString& Path);
    bool ImportModelAsNewScene(const FString& ModelPath);
    void PollAsyncSceneImport();
    bool SaveCurrentScene(const FString& TargetPath);
    void ShowSceneToast(const FString& Message);

    enum class EGpuCommitState : uint8
    {
        NotStarted = 0,
        Uploading,
        Finalizing,
        CompletedHold
    };

    struct FAsyncImportTask
    {
        std::thread CoordinatorThread;
        std::shared_ptr<struct FSceneImportProgress> Progress;
        TSharedPtr<UWorld> PendingWorld;
        std::atomic<bool> bCpuFinished{ false };
        std::atomic<bool> bCpuSucceeded{ false };
        EGpuCommitState GpuState = EGpuCommitState::NotStarted;
        std::chrono::steady_clock::time_point CompletedTime{};
        FString SourcePath;
        bool bIsModelImport = false;
        std::chrono::steady_clock::time_point StartTime;
    };

    TUniquePtr<FAsyncImportTask> ActiveImportTask;
    SSceneImportModal ImportModal;

    VkDescriptorPool_T* ImGuiDescriptorPool = nullptr;
    VkSampler_T* ViewportImGuiSampler = nullptr;
    VkDescriptorSet_T* ViewportImGuiDescSet = nullptr;

    FRHITextureRef ViewportRT;
    FRHITextureRef EditorCaptureRT;
    bool bEditorCaptureRTInitialized = false;
    bool bDumpEditorUI = false;
    FIntPoint ViewportRTSize{ 960, 540 };
    FIntPoint PendingViewportSize{ 960, 540 };
    EEditorRenderResolutionPreset RenderResPreset = EEditorRenderResolutionPreset::FitViewport;
    bool bRenderResPresetDirty = false;
    bool bViewportRTInitialized = false;
    bool bViewportHovered = false;
    bool bGizmoActive = false;
    bool bImGuiInitialized = false;
    bool bDockLayoutBuilt = false;

    TSharedPtr<UWorld> EditorWorld;
    TSharedPtr<UWorld> PIEWorld;
    bool bInPIE = false;
    bool bRequestEnterPIE = false;
    bool bRequestLaunchGame = false;
    FString PendingGameExeName;
    FString PendingGameArgs;
    FString PendingGameDisplayName;
    bool bPendingPIESuspendFlush = false;
    bool bPendingPIESwapchainRecreate = false;
    void* PIEProcessHandle = nullptr;
    uint32 PIEProcessId = 0;
    FString PIESnapshotPath;

    SRenderGraphEditor RenderGraphEditor;
    SSequencerPanel SequencerPanel;
    SAnimStateMachinePanel AnimStateMachinePanel;
    SViewportPanel ViewportPanel;
    SOutlinerPanel OutlinerPanel;
    SDetailsPanel DetailsPanel;
    SProfilerPanel ProfilerPanel;
    EInspectorMode InspectorMode = EInspectorMode::SceneNode;
    bool bRequestFocusDetails = false;
    FPinInspectSelection InspectSelection;
    TArray<FStageRuntimeStats> CachedStageStats;
    FSceneGeometryStats CachedSceneStats;
    bool bShowSceneStatsHud = true;
    bool bDeveloperMode = false;
    bool bPendingFreezeCapture = false;
    bool bRequestFocusProfilerTimeline = false;
    bool bRequestFocusRenderGraph = false;
    struct FEditorPassSnapshotHook;
    TUniquePtr<FEditorPassSnapshotHook> PassSnapshotHook;
    TArray<FString> CachedExpandedPassKeys;
    TArray<FBufferInspectRequest> CachedRequestedBuffers;
    TArray<uint16> FontGlyphRanges;
    FString SceneStatusToast;
    float SceneStatusToastTimer = 0.0f;
    float SmoothedFps = 60.0f;

    // M18 Cross-platform game export modal state
    bool bShowExportModal = false;
    FGameExportConfig ExportConfig;
    FExportProgress ExportProgress;
    char ExportGameNameBuf[128] = "UnicornDemo";
    char ExportOutputDirBuf[512] = "";
    char ExportIconPathBuf[512] = "";
};
