#pragma once

#include "RenderPipeline.h"

struct ImDrawList;
struct ImVec2;

struct FPinInspectSelection
{
    FString PinName;
    FString DisplayLabel;
    EPinInspectMode Mode = EPinInspectMode::RawPassthrough;
    bool IsActive() const { return !PinName.empty(); }
    void Clear()
    {
        PinName.clear();
        DisplayLabel.clear();
        Mode = EPinInspectMode::RawPassthrough;
    }
};

enum class ERenderGraphViewMode : uint8
{
    StageView = 0,
    LiveCompiledDAG
};

// Falcor-style Chinese Render Graph Editor with dual modes:
// - Stage View: fixed/extensible stage slots, right-click hot-swap, Ctrl+hover tooltip
// - Live RDG DAG: real-time compiled RDG pass graph, active/culled status, resource dependency edges
class SRenderGraphEditor
{
public:
    void Draw(
        FRenderPipeline& Pipeline,
        const TArray<FStageRuntimeStats>& Stats,
        const FIntPoint& ViewportSize,
        FPinInspectSelection& InOutInspect);

    void ResetView()
    {
        PanOffset = { 24.0f, 18.0f };
        Zoom = 0.72f;
    }

    const FString& GetSelectedStageId() const { return SelectedStageId; }
    void SetSelectedStageId(const FString& InStageId) { SelectedStageId = InStageId; }
    bool ConsumeStageClicked(bool* OutFocusDetails = nullptr)
    {
        const bool b = bStageJustClicked;
        if (OutFocusDetails) *OutFocusDetails = bStageFocusDetailsRequested;
        bStageJustClicked = false;
        bStageFocusDetailsRequested = false;
        return b;
    }

private:
    void DrawLiveCompiledDAG(
        FRenderPipeline& Pipeline,
        ImDrawList* DL,
        const ImVec2& CanvasP0,
        const ImVec2& CanvasSize,
        bool bCanvasHovered);

    struct FStageEdge
    {
        const char* FromStage;
        const char* ToStage;
        bool bDashed = false;
        const char* LabelKey = nullptr;
    };

    struct FVec2 { float X = 0.0f; float Y = 0.0f; };
    FVec2 PanOffset{ 24.0f, 18.0f };
    float Zoom = 0.72f;
    TMap<FString, FVec2> RayTracingNodePos;
    ERenderGraphViewMode ViewMode = ERenderGraphViewMode::StageView;
    FString ContextMenuStageId;
    FString PreviewMenuStageId;
    FString DraggingStageId;
    FString SelectedStageId = "GlobalIllumination";
    bool bStageJustClicked = false;
    bool bStageFocusDetailsRequested = false;
    FString StatusToast;
    float StatusToastTimer = 0.0f;
};
