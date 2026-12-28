#pragma once

#include "CoreMinimal.h"

class UWorld;
struct FSceneNode;

// Decoupled demo scene population helpers (extracted from UWorld core in M11)
class FDemoSceneHelpers
{
public:
    static void PopulateDefaultDemoEffects(UWorld& World);
    static void BakeDefaultLightTrack(UWorld& World, FSceneNode& Node, uint32 Index, uint32 Total);
};
