#pragma once

#include "StaticMesh.h"

// Geometry optimization & Meshlet builder powered by meshoptimizer
class FMeshProcessor
{
public:
    static constexpr uint32 MaxMeshletVertices = 64;
    static constexpr uint32 MaxMeshletTriangles = 124;

    static void OptimizeLOD(FStaticMeshLOD& LOD);
    static void BuildMeshlets(FStaticMeshLOD& LOD);
    static FStaticMeshLOD GenerateSimplifiedLOD(const FStaticMeshLOD& SourceLOD, float TargetRatio);
    static FBox ComputeBounds(const FStaticMeshLOD& LOD);
};
