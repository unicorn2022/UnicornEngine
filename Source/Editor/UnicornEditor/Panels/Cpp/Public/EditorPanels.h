#pragma once

#include "World.h"
#include "RenderPipeline.h"
#include "RenderGraphEditorPanel.h"

struct FViewportPanelResult
{
    FIntPoint DesiredSize{ 1280, 720 };
    bool bHovered = false;
};

class SViewportPanel
{
public:
    FViewportPanelResult Draw(
        void* ImGuiViewportTexId,
        const FIntPoint& CurrentRTSize,
        float Fps,
        const FRenderPipeline& Pipeline,
        FPinInspectSelection& InOutInspect);
};

class SOutlinerPanel
{
public:
    int32 SelectedItemIndex = 0;
    void Draw(UWorld& World);
};

class SDetailsPanel
{
public:
    void Draw(UWorld& World, FRenderPipeline& Pipeline);
};

class SProfilerPanel
{
public:
    void Draw(
        const TArray<FStageRuntimeStats>& Stats,
        uint32 ActivePasses,
        uint32 CulledPasses,
        uint64 PeakTransientBytes,
        uint64 ValidationErrors);
};
