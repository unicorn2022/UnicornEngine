#pragma once

#include "World.h"

struct FSequencerPanelResult
{
    bool bSequenceModifiedOrScrubbed = false;
    bool bActiveSequenceChanged = false;
};

struct FSceneBgmStatus;

// UE Sequencer-style visual timeline panel for Transform keyframe animation
// and Skeletal Animation clip tracks with overlapping Cross-Fade blending.
class SSequencerPanel
{
public:
    FSequencerPanelResult Draw(
        UWorld& World,
        uint64& InOutSelectedNodeId,
        float DeltaSec,
        const FSceneBgmStatus* BgmStatus = nullptr);

private:
    enum class ESectionDragMode : uint8
    {
        None = 0,
        Move,
        ResizeLeft,
        ResizeRight
    };

    uint64 SelectedTrackNodeId = 0;
    int32 SelectedKeyIndex = -1;
    uint64 SelectedSkelTrackNodeId = 0;
    int32 SelectedSectionIndex = -1;
    bool bScrubbingRuler = false;
    bool bDraggingKey = false;
    uint64 DragKeyNodeId = 0;
    int32 DragKeyIndex = -1;
    ESectionDragMode SectionDragMode = ESectionDragMode::None;
    uint64 DragSectionNodeId = 0;
    int32 DragSectionIndex = -1;
    float DragStartMouseX = 0.0f;
    float DragOrigStart = 0.0f;
    float DragOrigEnd = 0.0f;
    uint64 ContextMenuNodeId = 0;
    int32 ContextMenuKeyIndex = -1;
    bool bOpenKeyContextMenu = false;
    uint64 ContextMenuSecNodeId = 0;
    int32 ContextMenuSecIndex = -1;
    bool bOpenSecContextMenu = false;
    FString StatusToast;
    float StatusToastTimer = 0.0f;
};
