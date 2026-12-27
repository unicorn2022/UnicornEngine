#pragma once

#include "World.h"

struct FSequencerPanelResult
{
    bool bSequenceModifiedOrScrubbed = false;
};

// UE Sequencer-style visual timeline panel for Transform keyframe animation
// (Position / Rotation / Scale only)
class SSequencerPanel
{
public:
    FSequencerPanelResult Draw(UWorld& World, uint64& InOutSelectedNodeId, float DeltaSec);

private:
    uint64 SelectedTrackNodeId = 0;
    int32 SelectedKeyIndex = -1;
    bool bScrubbingRuler = false;
    bool bDraggingKey = false;
    uint64 DragKeyNodeId = 0;
    int32 DragKeyIndex = -1;
    uint64 ContextMenuNodeId = 0;
    int32 ContextMenuKeyIndex = -1;
    bool bOpenKeyContextMenu = false;
    FString StatusToast;
    float StatusToastTimer = 0.0f;
};
