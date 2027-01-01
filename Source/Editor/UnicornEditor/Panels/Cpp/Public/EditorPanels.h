#pragma once

#include "World.h"
#include "RenderPipeline.h"
#include "RenderGraphEditorPanel.h"
#include "Profiling/ThreadTimelineProfiler.h"

enum class EGizmoMode : uint8
{
    Translate = 0,
    Rotate    = 1,
    Scale     = 2
};

struct FViewportPanelResult
{
    FIntPoint DesiredSize{ 1280, 720 };
    bool bHovered = false;
    bool bGizmoActive = false;
};

class SViewportPanel
{
public:
    EGizmoMode GizmoMode = EGizmoMode::Translate;

    FViewportPanelResult Draw(
        void* ImGuiViewportTexId,
        const FIntPoint& CurrentRTSize,
        float Fps,
        const FRenderPipeline& Pipeline,
        FPinInspectSelection& InOutInspect,
        UWorld* World,
        uint64 SelectedNodeId,
        const FSceneView& SceneView,
        const FSceneGeometryStats& SceneStats,
        bool bShowSceneStatsHud,
        bool bAllowGizmo,
        bool bAllowHotkeys);

private:
    enum class EGizmoAxis : uint8
    {
        None = 0,
        X, Y, Z,
        XY, XZ, YZ,
        Uniform
    };

    bool DrawAndInteractGizmo(
        UWorld& World,
        FSceneNode& Node,
        const FSceneView& View,
        float ImgX, float ImgY, float ImgW, float ImgH,
        bool bViewportHovered,
        bool bAllowInteract);

    EGizmoAxis ActiveAxis = EGizmoAxis::None;
    EGizmoAxis HoveredAxis = EGizmoAxis::None;
    uint64 DragNodeId = 0;
    FVector DragStartWorldPos = FVector::ZeroVector();
    FVector DragStartHitPoint = FVector::ZeroVector();
    FVector DragStartDirOnPlane = FVector::ForwardVector();
    FTransformComponent DragStartTransform;
    float DragStartScreenX = 0.0f;
    float DragStartScreenY = 0.0f;
};

enum class EInspectorMode : uint8
{
    SceneNode = 0,
    RenderStage = 1
};

class SOutlinerPanel
{
public:
    uint64 SelectedNodeId = 0;
    void Draw(UWorld& World);
    bool ConsumeNodeClicked()
    {
        const bool b = bNodeJustClicked;
        bNodeJustClicked = false;
        return b;
    }

private:
    void DrawNodeTree(UWorld& World, uint64 NodeId, const FString& FilterLower);
    bool NodeMatchesFilter(const UWorld& World, uint64 NodeId, const FString& FilterLower) const;

    char SearchBuf[128]{};
    uint64 PendingDeleteNodeId = 0;
    bool bNodeJustClicked = false;
};

class SDetailsPanel
{
public:
    void Draw(
        UWorld& World,
        FRenderPipeline& Pipeline,
        const FGPUScene& GPUScene,
        uint64& InOutSelectedNodeId,
        FString& InOutSelectedStageId,
        EInspectorMode& InOutMode,
        FPinInspectSelection& InOutInspect,
        bool bRequestFocus);
};

struct FBufferSnapshotData
{
    uint64 TotalBufferBytes = 0;
    uint64 ByteOffset = 0;
    TArray<uint8> Bytes;
};

struct FBufferInspectRequest
{
    FString SnapshotKey;
    uint64 ByteOffset = 0;
};

struct FTexturePixelSnapshot
{
    uint32 Width = 0;
    uint32 Height = 0;
    uint32 OrigWidth = 0;
    uint32 OrigHeight = 0;
    EPixelFormat OrigFormat = EPixelFormat::Unknown;
    float NearZ = 10.0f;
    uint64 Gen = 0;
    TArray<float> RGBA32F;
};

struct FTextureInspectRequest
{
    bool bActive = false;
    FString SnapshotKey;
    uint32 InspectMode = 0;
    uint32 ChannelMask = 0xFu;
};

struct FProfilerFrozenSnapshot
{
    uint64 FrameIndex = 0;
    uint32 ActivePasses = 0;
    uint32 CulledPasses = 0;
    uint64 PeakTransientBytes = 0;
    uint64 AliasedSavedBytes = 0;
    uint64 GPUSceneBytes = 0;
    uint64 ValidationErrors = 0;
    float RealGpuFrameMs = 0.0f;
    FRHIMemoryStats MemStats{};
    bool bHasMemStats = false;
    FSceneGeometryStats SceneStats{};
    TArray<FStageRuntimeStats> StageStats;
    TArray<FFrameTimelineSnapshot> TimelineFrames;
    FPipelineSummaryMetrics TimelineSummary{};
    TMap<FString, FBufferSnapshotData> BufferSnapshots;
};

struct FProfilerDrawResult
{
    bool bRequestFreezeCapture = false;
    bool bRequestResume = false;
    bool bRequestClearSnapshots = false;
};

class SProfilerPanel
{
public:
    FProfilerDrawResult Draw(
        bool* pOpen,
        const TArray<FStageRuntimeStats>& LiveStats,
        const FSceneGeometryStats& LiveSceneStats,
        uint32 LiveActivePasses,
        uint32 LiveCulledPasses,
        uint64 LivePeakTransientBytes,
        uint64 LiveValidationErrors,
        bool bFocusTimelineTab = false,
        uint64 LiveAliasedSavedBytes = 0,
        uint64 LiveGPUSceneBytes = 0,
        std::function<void*(const FString& SnapshotKey)> LookupPreviewTex = nullptr,
        std::function<bool(const FString& SnapshotKey, FBufferSnapshotData& OutData)> LookupBufferData = nullptr,
        std::function<void*(const FTextureInspectRequest& Req)> LookupInspectTex = nullptr,
        std::function<bool(const FString& SnapshotKey, FTexturePixelSnapshot& OutPixels)> LookupTexturePixels = nullptr);

    bool IsPaused() const { return bPaused; }
    bool IsTimingAndVramOnly() const { return bTimingAndVramOnly; }
    void SetPaused(bool bInPaused) { bPaused = bInPaused; }
    void CommitFrozenSnapshot(FProfilerFrozenSnapshot Snapshot);
    const TArray<FString>& GetExpandedPassKeys() const { return ActiveExpandedPassKeys; }
    const TArray<FBufferInspectRequest>& GetRequestedBuffers() const { return ActiveRequestedBuffers; }

    bool IsTextureViewerOpen() const { return bTextureViewerOpen; }
    void CloseTextureViewer() { bTextureViewerOpen = false; }
    FTextureInspectRequest GetActiveTextureInspectRequest() const
    {
        FTextureInspectRequest Req;
        Req.bActive = bTextureViewerOpen && !ViewerSnapshotKey.empty();
        Req.SnapshotKey = ViewerSnapshotKey;
        Req.InspectMode = ViewerInspectMode;
        Req.ChannelMask = ViewerChannelMask;
        return Req;
    }

private:
    void DrawThreeThreadTimelineTab(const FSceneGeometryStats& SceneStats);
    void DrawFullscreenTextureViewer(
        float Scale,
        std::function<void*(const FString& SnapshotKey)> LookupPreviewTex,
        std::function<void*(const FTextureInspectRequest& Req)> LookupInspectTex,
        std::function<bool(const FString& SnapshotKey, FTexturePixelSnapshot& OutPixels)> LookupTexturePixels);

    bool bPaused = false;
    bool bTimingAndVramOnly = false;
    bool bHasFrozenSnapshot = false;
    bool bMaximized = false;
    bool bRestoreWindowBounds = false;
    float SavedWinX = 80.0f;
    float SavedWinY = 60.0f;
    float SavedWinW = 1080.0f;
    float SavedWinH = 720.0f;
    bool bShowHandoffArrows = true;
    bool bShowFrameBorders = true;
    bool bDefaultGpuTabApplied = false;
    FProfilerFrozenSnapshot FrozenSnapshot{};
    TArray<FFrameTimelineSnapshot> FrozenFrames;
    FPipelineSummaryMetrics FrozenSummary{};
    TArray<FString> ActiveExpandedPassKeys;
    TArray<FBufferInspectRequest> ActiveRequestedBuffers;

    struct FBufferInspectUIState
    {
        bool bExpanded = false;
        int StartIndex = 0;
        int MaxCount = 10;
        bool bValidOnly = true;
    };
    TMap<FString, FBufferInspectUIState> BufferInspectStates;

    // Fullscreen Texture Viewer state
    bool bTextureViewerOpen = false;
    FString ViewerSnapshotKey;
    FRDGPassResourceRef ViewerRes{};
    uint32 ViewerInspectMode = 0;
    uint32 ViewerChannelMask = 0xFu;
    float ViewerZoom = 1.0f;
    float ViewerPanX = 0.0f;
    float ViewerPanY = 0.0f;
    bool bViewerFitOnce = true;
};

struct FSceneImportProgress;

class SSceneImportModal
{
public:
    void Draw(FSceneImportProgress* Progress, float ElapsedSeconds);

private:
    float SmoothedOverall = 0.0f;
    TArray<float> SmoothedStages;
};
