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

class SProfilerPanel
{
public:
    void Draw(
        const TArray<FStageRuntimeStats>& Stats,
        const FSceneGeometryStats& SceneStats,
        uint32 ActivePasses,
        uint32 CulledPasses,
        uint64 PeakTransientBytes,
        uint64 ValidationErrors,
        bool bFocusTimelineTab = false,
        uint64 AliasedSavedBytes = 0,
        uint64 GPUSceneBytes = 0);

private:
    void DrawThreeThreadTimelineTab(const FSceneGeometryStats& SceneStats);

    bool bPaused = false;
    bool bShowHandoffArrows = true;
    bool bShowFrameBorders = true;
    TArray<FFrameTimelineSnapshot> FrozenFrames;
    FPipelineSummaryMetrics FrozenSummary{};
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
