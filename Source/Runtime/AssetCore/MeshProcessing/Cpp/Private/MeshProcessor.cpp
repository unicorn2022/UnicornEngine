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
    LOD.MeshletDrawIndices.clear();

    if (LOD.Vertices.empty() || LOD.Indices.empty())
    {
        return;
    }

    // Build meshlets per material section so each meshlet has a single uniform material
    TArray<FStaticMeshSection> FallbackSections;
    const TArray<FStaticMeshSection>* SectionsToProcess = &LOD.Sections;
    if (LOD.Sections.empty())
    {
        FallbackSections.push_back({ 0u, 0u, static_cast<uint32>(LOD.Indices.size()) });
        SectionsToProcess = &FallbackSections;
    }

    for (const auto& Sec : *SectionsToProcess)
    {
        if (Sec.IndexCount < 3 || Sec.FirstIndex + Sec.IndexCount > LOD.Indices.size())
        {
            continue;
        }

        const size_t MaxMeshlets = meshopt_buildMeshletsBound(Sec.IndexCount, MaxMeshletVertices, MaxMeshletTriangles);
        TArray<meshopt_Meshlet> RawMeshlets(MaxMeshlets);
        TArray<uint32> SecMeshletVertices(MaxMeshlets * MaxMeshletVertices);
        TArray<uint8> SecMeshletTriangles(MaxMeshlets * MaxMeshletTriangles * 3);

        const size_t MeshletCount = meshopt_buildMeshlets(
            RawMeshlets.data(),
            SecMeshletVertices.data(),
            SecMeshletTriangles.data(),
            LOD.Indices.data() + Sec.FirstIndex,
            Sec.IndexCount,
            &LOD.Vertices[0].Position[0],
            LOD.Vertices.size(),
            sizeof(FStaticMeshVertex),
            MaxMeshletVertices,
            MaxMeshletTriangles,
            0.5f);

        RawMeshlets.resize(MeshletCount);
        if (MeshletCount == 0)
        {
            continue;
        }

        const auto& Last = RawMeshlets.back();
        SecMeshletVertices.resize(Last.vertex_offset + Last.vertex_count);
        SecMeshletTriangles.resize(Last.triangle_offset + ((Last.triangle_count * 3 + 3) & ~3u));

        const uint32 BaseVertOff = static_cast<uint32>(LOD.MeshletVertices.size());
        const uint32 BaseTriOff = static_cast<uint32>(LOD.MeshletTriangles.size());
        LOD.MeshletVertices.insert(LOD.MeshletVertices.end(), SecMeshletVertices.begin(), SecMeshletVertices.end());
        LOD.MeshletTriangles.insert(LOD.MeshletTriangles.end(), SecMeshletTriangles.begin(), SecMeshletTriangles.end());

        LOD.Meshlets.reserve(LOD.Meshlets.size() + MeshletCount);
        for (const auto& RM : RawMeshlets)
        {
            const uint32* MLVerts = &LOD.MeshletVertices[BaseVertOff + RM.vertex_offset];
            const uint8* MLTris = &LOD.MeshletTriangles[BaseTriOff + RM.triangle_offset];

            const meshopt_Bounds Bounds = meshopt_computeMeshletBounds(
                MLVerts,
                MLTris,
                RM.triangle_count,
                &LOD.Vertices[0].Position[0],
                LOD.Vertices.size(),
                sizeof(FStaticMeshVertex));

            const uint32 FirstDrawIdx = static_cast<uint32>(LOD.MeshletDrawIndices.size());
            LOD.MeshletDrawIndices.reserve(FirstDrawIdx + RM.triangle_count * 3);
            for (uint32 T = 0; T < RM.triangle_count * 3; ++T)
            {
                LOD.MeshletDrawIndices.push_back(MLVerts[MLTris[T]]);
            }

            FMeshlet Out;
            std::memcpy(Out.BoundsCenter, Bounds.center, sizeof(Out.BoundsCenter));
            Out.BoundsRadius = Bounds.radius;
            std::memcpy(Out.ConeApex, Bounds.cone_apex, sizeof(Out.ConeApex));
            std::memcpy(Out.ConeAxis, Bounds.cone_axis, sizeof(Out.ConeAxis));
            Out.ConeCutoff = (std::isfinite(Bounds.cone_cutoff) && Bounds.cone_cutoff > -1.0f && Bounds.cone_cutoff < 0.999f)
                ? Bounds.cone_cutoff : 1.0f;
            Out.FirstDrawIndex = FirstDrawIdx;
            Out.VertexCount = RM.vertex_count;
            Out.TriangleCount = RM.triangle_count;
            Out.MaterialIndex = Sec.MaterialIndex;
            Out.Pad = 0;
            LOD.Meshlets.push_back(Out);
        }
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
