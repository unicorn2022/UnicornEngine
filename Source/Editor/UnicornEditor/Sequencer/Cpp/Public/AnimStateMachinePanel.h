#pragma once

#include "World.h"

class SAnimStateMachinePanel
{
public:
    void Draw(UWorld& World, uint64& InOutSelectedNodeId, float DeltaSec);

private:
    uint64 ActiveSkelNodeId = 0;
    int32 SelectedStateIdx = 0;
    int32 DragStateIdx = -1;
    FVector2D DragStartOffset{ 0.0f, 0.0f };
    FString StatusToast;
    float StatusToastTimer = 0.0f;
};
