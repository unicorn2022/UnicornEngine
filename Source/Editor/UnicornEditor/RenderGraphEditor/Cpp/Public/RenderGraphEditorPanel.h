#pragma once

#include "RenderPipeline.h"

struct FPinInspectSelection
{
    FString PinName;
    EPinInspectMode Mode = EPinInspectMode::RawPassthrough;
    bool IsActive() const { return !PinName.empty(); }
    void Clear()
    {
        PinName.clear();
        Mode = EPinInspectMode::RawPassthrough;
    }
};

// Falcor-style fixed-topology Chinese Render Graph Editor:
// - Shows all 11 fixed stage slots and connections by default (zero broken wires)
// - Right-click any stage node to swap implementation or switch to NullRenderPass (zero-cost pass-through)
// - Ctrl + hover any node for full Inputs / Outputs / Private Resources / RAM & VRAM tooltip
// - Click output pin dot to inspect intermediate texture in main Viewport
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

private:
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
    FString ContextMenuStageId;
    FString DraggingStageId;
    FString StatusToast;
    float StatusToastTimer = 0.0f;
};
