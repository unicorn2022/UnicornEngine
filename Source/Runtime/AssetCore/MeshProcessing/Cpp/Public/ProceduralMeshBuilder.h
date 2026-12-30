#pragma once

#include "StaticMesh.h"

// Lightweight procedural PBR mesh factory for arenas, props, barriers, and stylized characters.
// Automatically computes smooth/flat normals, tangents, UVs, Meshlets, and local bounds.
class FProceduralMeshBuilder
{
public:
    static TSharedPtr<UStaticMesh> CreateBox(
        const FVector& HalfExtents,
        const FMaterialAssetData& Material,
        const FString& DebugName = "ProcBox");

    static TSharedPtr<UStaticMesh> CreateCylinder(
        float RadiusTop,
        float RadiusBottom,
        float Height,
        uint32 Segments,
        const FMaterialAssetData& Material,
        const FString& DebugName = "ProcCylinder");

    static TSharedPtr<UStaticMesh> CreateRing(
        float InnerRadius,
        float OuterRadius,
        float Height,
        uint32 Segments,
        const FMaterialAssetData& Material,
        const FString& DebugName = "ProcRing");

    static TSharedPtr<UStaticMesh> CreateOctagonalPlatform(
        float Radius,
        float Thickness,
        const FMaterialAssetData& Material,
        const FString& DebugName = "ProcOctPlatform");

    static TSharedPtr<UStaticMesh> CreateSphere(
        float Radius,
        uint32 Slices,
        uint32 Stacks,
        const FMaterialAssetData& Material,
        const FString& DebugName = "ProcSphere");

    static TSharedPtr<UStaticMesh> CreateCapsule(
        float Radius,
        float HalfHeight,
        uint32 Segments,
        const FMaterialAssetData& Material,
        const FString& DebugName = "ProcCapsule");

    // Multi-section stylized character silhouette (armor torso, shoulders, head, weapon/crown).
    static TSharedPtr<UStaticMesh> CreateStylizedFighter(
        const FVector& PrimaryColor,
        const FVector& AccentColor,
        bool bIsBoss = false,
        const FString& DebugName = "ProcFighter");
};
