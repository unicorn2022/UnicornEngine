#pragma once

#include "StaticMesh.h"
#include "AssetImporter.h"

// Geometry optimization & Meshlet builder powered by meshoptimizer
class FMeshProcessor
{
public:
    static constexpr uint32 MaxMeshletVertices = 256;
    static constexpr uint32 MaxMeshletTriangles = 128;

    static void OptimizeLOD(FStaticMeshLOD& LOD, FSceneImportProgress* Progress = nullptr);
    // M38-2 (VIS-04): Orthogonalized tangent + exact bitangent handedness (W = +1 / -1) generation
    static void ComputeTangents(FStaticMeshLOD& LOD);
    static void BuildMeshlets(
        FStaticMeshLOD& LOD,
        FSceneImportProgress* Progress = nullptr,
        ESceneImportStage TargetStage = ESceneImportStage::OptimizingMeshlets,
        float ProgressBase = 0.5f,
        float ProgressSpan = 0.5f);
    static FStaticMeshLOD GenerateSimplifiedLOD(
        const FStaticMeshLOD& SourceLOD,
        float TargetRatio,
        FSceneImportProgress* Progress = nullptr);
    static void BuildClusterDAG(
        FStaticMeshRenderData& RenderData,
        FSceneImportProgress* Progress = nullptr);
    static FBox ComputeBounds(const FStaticMeshLOD& LOD);
};
