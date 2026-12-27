#include "MeshProcessor.h"
#include <meshoptimizer.h>

void FMeshProcessor::OptimizeLOD(FStaticMeshLOD& LOD)
{
    if (LOD.Vertices.empty() || LOD.Indices.empty())
    {
        return;
    }

    // Optimize vertex cache & overdraw per section so material bindings stay intact
    for (auto& Sec : LOD.Sections)
    {
        if (Sec.IndexCount < 3) continue;
        uint32* SecIndices = LOD.Indices.data() + Sec.FirstIndex;
        meshopt_optimizeVertexCache(SecIndices, SecIndices, Sec.IndexCount, LOD.Vertices.size());
        meshopt_optimizeOverdraw(SecIndices, SecIndices, Sec.IndexCount,
            &LOD.Vertices[0].Position[0], LOD.Vertices.size(), sizeof(FStaticMeshVertex), 1.05f);
    }
}

void FMeshProcessor::BuildMeshlets(FStaticMeshLOD& LOD)
{
    LOD.Meshlets.clear();
    LOD.MeshletVertices.clear();
    LOD.MeshletTriangles.clear();

    if (LOD.Vertices.empty() || LOD.Indices.empty())
    {
        return;
    }

    const size_t MaxMeshlets = meshopt_buildMeshletsBound(LOD.Indices.size(), MaxMeshletVertices, MaxMeshletTriangles);
    TArray<meshopt_Meshlet> RawMeshlets(MaxMeshlets);
    LOD.MeshletVertices.resize(MaxMeshlets * MaxMeshletVertices);
    LOD.MeshletTriangles.resize(MaxMeshlets * MaxMeshletTriangles * 3);

    const size_t MeshletCount = meshopt_buildMeshlets(
        RawMeshlets.data(),
        LOD.MeshletVertices.data(),
        LOD.MeshletTriangles.data(),
        LOD.Indices.data(),
        LOD.Indices.size(),
        &LOD.Vertices[0].Position[0],
        LOD.Vertices.size(),
        sizeof(FStaticMeshVertex),
        MaxMeshletVertices,
        MaxMeshletTriangles,
        0.5f);

    RawMeshlets.resize(MeshletCount);
    if (MeshletCount > 0)
    {
        const auto& Last = RawMeshlets.back();
        LOD.MeshletVertices.resize(Last.vertex_offset + Last.vertex_count);
        LOD.MeshletTriangles.resize(Last.triangle_offset + ((Last.triangle_count * 3 + 3) & ~3u));
    }
    else
    {
        LOD.MeshletVertices.clear();
        LOD.MeshletTriangles.clear();
    }

    LOD.Meshlets.reserve(MeshletCount);
    for (const auto& RM : RawMeshlets)
    {
        const meshopt_Bounds Bounds = meshopt_computeMeshletBounds(
            &LOD.MeshletVertices[RM.vertex_offset],
            &LOD.MeshletTriangles[RM.triangle_offset],
            RM.triangle_count,
            &LOD.Vertices[0].Position[0],
            LOD.Vertices.size(),
            sizeof(FStaticMeshVertex));

        FMeshlet Out;
        Out.VertexOffset = RM.vertex_offset;
        Out.TriangleOffset = RM.triangle_offset;
        Out.VertexCount = RM.vertex_count;
        Out.TriangleCount = RM.triangle_count;
        std::memcpy(Out.BoundsCenter, Bounds.center, sizeof(Out.BoundsCenter));
        Out.BoundsRadius = Bounds.radius;
        std::memcpy(Out.ConeApex, Bounds.cone_apex, sizeof(Out.ConeApex));
        std::memcpy(Out.ConeAxis, Bounds.cone_axis, sizeof(Out.ConeAxis));
        Out.ConeCutoff = Bounds.cone_cutoff;
        LOD.Meshlets.push_back(Out);
    }
}

FStaticMeshLOD FMeshProcessor::GenerateSimplifiedLOD(const FStaticMeshLOD& SourceLOD, float TargetRatio)
{
    FStaticMeshLOD Out;
    if (SourceLOD.Vertices.empty() || SourceLOD.Indices.empty())
    {
        return Out;
    }

    Out.Vertices = SourceLOD.Vertices;
    const size_t TargetIndexCount = std::max<size_t>(3, static_cast<size_t>(SourceLOD.Indices.size() * TargetRatio));
    Out.Indices.resize(SourceLOD.Indices.size());

    float Error = 0.0f;
    const size_t ActualCount = meshopt_simplify(
        Out.Indices.data(),
        SourceLOD.Indices.data(),
        SourceLOD.Indices.size(),
        &Out.Vertices[0].Position[0],
        Out.Vertices.size(),
        sizeof(FStaticMeshVertex),
        TargetIndexCount,
        0.02f,
        0,
        &Error);
    Out.Indices.resize(ActualCount);
    Out.Sections.push_back({ 0, 0, static_cast<uint32>(ActualCount) });
    return Out;
}

FBox FMeshProcessor::ComputeBounds(const FStaticMeshLOD& LOD)
{
    FBox Box;
    if (LOD.Vertices.empty())
    {
        return Box;
    }

    FVector MinP(LOD.Vertices[0].Position[0], LOD.Vertices[0].Position[1], LOD.Vertices[0].Position[2]);
    FVector MaxP = MinP;
    for (const auto& V : LOD.Vertices)
    {
        MinP.X = std::min(MinP.X, V.Position[0]); MinP.Y = std::min(MinP.Y, V.Position[1]); MinP.Z = std::min(MinP.Z, V.Position[2]);
        MaxP.X = std::max(MaxP.X, V.Position[0]); MaxP.Y = std::max(MaxP.Y, V.Position[1]); MaxP.Z = std::max(MaxP.Z, V.Position[2]);
    }
    Box.Min = MinP;
    Box.Max = MaxP;
    Box.bIsValid = true;
    return Box;
}
