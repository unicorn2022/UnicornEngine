#include "MeshProcessor.h"
#include "HAL/TaskGraph.h"
#include <meshoptimizer.h>

void FMeshProcessor::OptimizeLOD(FStaticMeshLOD& LOD, FSceneImportProgress* Progress)
{
    if (LOD.Vertices.empty() || LOD.Indices.empty())
    {
        return;
    }

    const uint32 SectionCount = static_cast<uint32>(LOD.Sections.size());
    std::atomic<uint32> CompletedSections{ 0 };

    // Optimize vertex cache & overdraw per section in parallel (each section owns a disjoint index slice)
    FTaskGraph::Get().ParallelFor(SectionCount, [&](uint32 SecIdx)
    {
        if (Progress && Progress->IsCancelled())
        {
            return;
        }
        auto& Sec = LOD.Sections[SecIdx];
        if (Sec.IndexCount >= 3 && Sec.FirstIndex + Sec.IndexCount <= LOD.Indices.size())
        {
            uint32* SecIndices = LOD.Indices.data() + Sec.FirstIndex;
            meshopt_optimizeVertexCache(SecIndices, SecIndices, Sec.IndexCount, LOD.Vertices.size());
            meshopt_optimizeOverdraw(SecIndices, SecIndices, Sec.IndexCount,
                &LOD.Vertices[0].Position[0], LOD.Vertices.size(), sizeof(FStaticMeshVertex), 1.05f);
        }

        const uint32 Done = CompletedSections.fetch_add(1, std::memory_order_relaxed) + 1;
        if (Progress)
        {
            const float Frac = 0.5f * (static_cast<float>(Done) / static_cast<float>(std::max(1u, SectionCount)));
            Progress->UpdateStageFraction(
                ESceneImportStage::OptimizingMeshlets,
                Frac,
                Done,
                static_cast<uint64>(SectionCount) * 2u,
                "优化顶点缓存与 Overdraw...");
        }
    });
}

void FMeshProcessor::BuildMeshlets(
    FStaticMeshLOD& LOD,
    FSceneImportProgress* Progress,
    ESceneImportStage TargetStage,
    float ProgressBase,
    float ProgressSpan)
{
    LOD.Meshlets.clear();
    LOD.MeshletVertices.clear();
    LOD.MeshletTriangles.clear();
    LOD.MeshletDrawIndices.clear();

    if (LOD.Vertices.empty() || LOD.Indices.empty())
    {
        return;
    }

    // Build meshlets per material section in parallel, then merge in deterministic section order
    TArray<FStaticMeshSection> FallbackSections;
    const TArray<FStaticMeshSection>* SectionsToProcess = &LOD.Sections;
    if (LOD.Sections.empty())
    {
        FallbackSections.push_back({ 0u, 0u, static_cast<uint32>(LOD.Indices.size()) });
        SectionsToProcess = &FallbackSections;
    }

    const uint32 SectionCount = static_cast<uint32>(SectionsToProcess->size());

    struct FSectionMeshletResult
    {
        TArray<FMeshlet> Meshlets;
        TArray<uint32> MeshletVertices;
        TArray<uint8> MeshletTriangles;
        TArray<uint32> MeshletDrawIndices;
    };

    TArray<FSectionMeshletResult> Results(SectionCount);
    std::atomic<uint32> CompletedSections{ 0 };
    std::atomic<uint64> TotalMeshletsBuilt{ 0 };

    FTaskGraph::Get().ParallelFor(SectionCount, [&](uint32 SecIdx)
    {
        if (Progress && Progress->IsCancelled())
        {
            return;
        }
        const auto& Sec = (*SectionsToProcess)[SecIdx];
        if (Sec.IndexCount < 3 || Sec.FirstIndex + Sec.IndexCount > LOD.Indices.size())
        {
            const uint32 Done = CompletedSections.fetch_add(1, std::memory_order_relaxed) + 1;
            if (Progress)
            {
                const float Frac = ProgressBase + ProgressSpan * (static_cast<float>(Done) / static_cast<float>(std::max(1u, SectionCount)));
                const uint64 DoneUnits = (ProgressBase >= 0.4f) ? (SectionCount + Done) : Done;
                Progress->UpdateStageFraction(TargetStage, Frac, DoneUnits, static_cast<uint64>(SectionCount) * 2u);
            }
            return;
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
        if (MeshletCount > 0)
        {
            const auto& Last = RawMeshlets.back();
            SecMeshletVertices.resize(Last.vertex_offset + Last.vertex_count);
            SecMeshletTriangles.resize(Last.triangle_offset + ((Last.triangle_count * 3 + 3) & ~3u));

            auto& Dst = Results[SecIdx];
            Dst.MeshletVertices = std::move(SecMeshletVertices);
            Dst.MeshletTriangles = std::move(SecMeshletTriangles);
            Dst.Meshlets.reserve(MeshletCount);

            for (const auto& RM : RawMeshlets)
            {
                if (Progress && Progress->IsCancelled())
                {
                    return;
                }
                const uint32* MLVerts = &Dst.MeshletVertices[RM.vertex_offset];
                const uint8* MLTris = &Dst.MeshletTriangles[RM.triangle_offset];

                const meshopt_Bounds Bounds = meshopt_computeMeshletBounds(
                    MLVerts,
                    MLTris,
                    RM.triangle_count,
                    &LOD.Vertices[0].Position[0],
                    LOD.Vertices.size(),
                    sizeof(FStaticMeshVertex));

                const uint32 LocalDrawIdx = static_cast<uint32>(Dst.MeshletDrawIndices.size());
                Dst.MeshletDrawIndices.reserve(LocalDrawIdx + RM.triangle_count * 3);
                for (uint32 T = 0; T < RM.triangle_count * 3; ++T)
                {
                    Dst.MeshletDrawIndices.push_back(MLVerts[MLTris[T]]);
                }

                FMeshlet Out;
                std::memcpy(Out.BoundsCenter, Bounds.center, sizeof(Out.BoundsCenter));
                Out.BoundsRadius = Bounds.radius;
                std::memcpy(Out.ConeApex, Bounds.cone_apex, sizeof(Out.ConeApex));
                std::memcpy(Out.ConeAxis, Bounds.cone_axis, sizeof(Out.ConeAxis));
                Out.ConeCutoff = (std::isfinite(Bounds.cone_cutoff) && Bounds.cone_cutoff > -1.0f && Bounds.cone_cutoff < 0.999f)
                    ? Bounds.cone_cutoff : 1.0f;
                Out.FirstDrawIndex = LocalDrawIdx;
                Out.VertexCount = RM.vertex_count;
                Out.TriangleCount = RM.triangle_count;
                Out.MaterialIndex = Sec.MaterialIndex;
                Out.Pad = 0;
                Dst.Meshlets.push_back(Out);
            }

            TotalMeshletsBuilt.fetch_add(static_cast<uint64>(MeshletCount), std::memory_order_relaxed);
        }

        const uint32 Done = CompletedSections.fetch_add(1, std::memory_order_relaxed) + 1;
        if (Progress)
        {
            const float Frac = ProgressBase + ProgressSpan * (static_cast<float>(Done) / static_cast<float>(std::max(1u, SectionCount)));
            const uint64 DoneUnits = (ProgressBase >= 0.4f) ? (SectionCount + Done) : Done;
            Progress->UpdateStageFraction(
                TargetStage,
                Frac,
                DoneUnits,
                static_cast<uint64>(SectionCount) * 2u,
                "构建 Meshlet: " + std::to_string(TotalMeshletsBuilt.load(std::memory_order_relaxed)));
        }
    });

    if (Progress && Progress->IsCancelled())
    {
        return;
    }

    size_t TotalML = 0, TotalMLV = 0, TotalMLT = 0, TotalMLD = 0;
    for (const auto& Src : Results)
    {
        TotalML += Src.Meshlets.size();
        TotalMLV += Src.MeshletVertices.size();
        TotalMLT += Src.MeshletTriangles.size();
        TotalMLD += Src.MeshletDrawIndices.size();
    }
    LOD.Meshlets.reserve(TotalML);
    LOD.MeshletVertices.reserve(TotalMLV);
    LOD.MeshletTriangles.reserve(TotalMLT);
    LOD.MeshletDrawIndices.reserve(TotalMLD);

    for (auto& Src : Results)
    {
        if (Src.Meshlets.empty())
        {
            continue;
        }
        const uint32 DrawBase = static_cast<uint32>(LOD.MeshletDrawIndices.size());
        LOD.MeshletVertices.insert(LOD.MeshletVertices.end(), Src.MeshletVertices.begin(), Src.MeshletVertices.end());
        LOD.MeshletTriangles.insert(LOD.MeshletTriangles.end(), Src.MeshletTriangles.begin(), Src.MeshletTriangles.end());
        LOD.MeshletDrawIndices.insert(LOD.MeshletDrawIndices.end(), Src.MeshletDrawIndices.begin(), Src.MeshletDrawIndices.end());
        for (auto& M : Src.Meshlets)
        {
            M.FirstDrawIndex += DrawBase;
            LOD.Meshlets.push_back(M);
        }
    }
}

FStaticMeshLOD FMeshProcessor::GenerateSimplifiedLOD(
    const FStaticMeshLOD& SourceLOD,
    float TargetRatio,
    FSceneImportProgress* Progress)
{
    FStaticMeshLOD Out;
    if (SourceLOD.Vertices.empty() || SourceLOD.Indices.empty())
    {
        return Out;
    }

    TArray<FStaticMeshSection> FallbackSections;
    const TArray<FStaticMeshSection>* Sections = &SourceLOD.Sections;
    if (SourceLOD.Sections.empty())
    {
        FallbackSections.push_back({ 0u, 0u, static_cast<uint32>(SourceLOD.Indices.size()) });
        Sections = &FallbackSections;
    }

    const uint32 SectionCount = static_cast<uint32>(Sections->size());
    TArray<TArray<uint32>> SimplifiedIndices(SectionCount);
    std::atomic<uint32> CompletedSections{ 0 };

    // Simplify each material section in parallel while preserving material assignments
    FTaskGraph::Get().ParallelFor(SectionCount, [&](uint32 SecIdx)
    {
        if (Progress && Progress->IsCancelled())
        {
            return;
        }
        const auto& Sec = (*Sections)[SecIdx];
        if (Sec.IndexCount >= 3 && Sec.FirstIndex + Sec.IndexCount <= SourceLOD.Indices.size())
        {
            auto& Dst = SimplifiedIndices[SecIdx];
            const size_t TargetCount = std::max<size_t>(3, static_cast<size_t>(Sec.IndexCount * TargetRatio));
            Dst.resize(Sec.IndexCount);
            float Error = 0.0f;
            const size_t ActualCount = meshopt_simplify(
                Dst.data(),
                SourceLOD.Indices.data() + Sec.FirstIndex,
                Sec.IndexCount,
                &SourceLOD.Vertices[0].Position[0],
                SourceLOD.Vertices.size(),
                sizeof(FStaticMeshVertex),
                TargetCount,
                0.02f,
                0,
                &Error);
            Dst.resize(ActualCount);
        }

        const uint32 Done = CompletedSections.fetch_add(1, std::memory_order_relaxed) + 1;
        if (Progress)
        {
            const float Frac = 0.5f * (static_cast<float>(Done) / static_cast<float>(std::max(1u, SectionCount)));
            Progress->UpdateStageFraction(
                ESceneImportStage::GeneratingLODs,
                Frac,
                Done,
                static_cast<uint64>(SectionCount) * 2u,
                "并行简化 LOD1 材质段...");
        }
    });

    if (Progress && Progress->IsCancelled())
    {
        return Out;
    }

    size_t TotalIdx = 0;
    for (const auto& S : SimplifiedIndices) TotalIdx += S.size();
    if (TotalIdx == 0)
    {
        return Out;
    }

    Out.Indices.reserve(TotalIdx);
    Out.Sections.reserve(SectionCount);
    for (uint32 SecIdx = 0; SecIdx < SectionCount; ++SecIdx)
    {
        const auto& S = SimplifiedIndices[SecIdx];
        if (S.empty()) continue;
        const uint32 FirstIdx = static_cast<uint32>(Out.Indices.size());
        Out.Indices.insert(Out.Indices.end(), S.begin(), S.end());
        Out.Sections.push_back({ (*Sections)[SecIdx].MaterialIndex, FirstIdx, static_cast<uint32>(S.size()) });
    }

    // Compact vertex buffer to only referenced vertices in LOD1 (saves significant disk & VRAM)
    TArray<uint32> Remap(SourceLOD.Vertices.size(), UINT32_MAX);
    Out.Vertices.reserve(std::min<size_t>(SourceLOD.Vertices.size(), Out.Indices.size()));
    for (uint32& Idx : Out.Indices)
    {
        if (Idx >= SourceLOD.Vertices.size()) continue;
        uint32& NewIdx = Remap[Idx];
        if (NewIdx == UINT32_MAX)
        {
            NewIdx = static_cast<uint32>(Out.Vertices.size());
            Out.Vertices.push_back(SourceLOD.Vertices[Idx]);
        }
        Idx = NewIdx;
    }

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

void FMeshProcessor::ComputeTangents(FStaticMeshLOD& LOD)
{
    const size_t VertCount = LOD.Vertices.size();
    const size_t IdxCount = LOD.Indices.size();
    if (VertCount == 0 || IdxCount < 3)
    {
        return;
    }

    TArray<FVector> Tan1(VertCount, FVector(0.0f, 0.0f, 0.0f));
    TArray<FVector> Tan2(VertCount, FVector(0.0f, 0.0f, 0.0f));

    for (size_t i = 0; i + 2 < IdxCount; i += 3)
    {
        const uint32 I0 = LOD.Indices[i + 0];
        const uint32 I1 = LOD.Indices[i + 1];
        const uint32 I2 = LOD.Indices[i + 2];
        if (I0 >= VertCount || I1 >= VertCount || I2 >= VertCount) continue;

        const auto& V0 = LOD.Vertices[I0];
        const auto& V1 = LOD.Vertices[I1];
        const auto& V2 = LOD.Vertices[I2];

        const FVector E1(V1.Position[0] - V0.Position[0], V1.Position[1] - V0.Position[1], V1.Position[2] - V0.Position[2]);
        const FVector E2(V2.Position[0] - V0.Position[0], V2.Position[1] - V0.Position[1], V2.Position[2] - V0.Position[2]);
        const float Du1 = V1.UV[0] - V0.UV[0];
        const float Dv1 = V1.UV[1] - V0.UV[1];
        const float Du2 = V2.UV[0] - V0.UV[0];
        const float Dv2 = V2.UV[1] - V0.UV[1];

        const float Det = Du1 * Dv2 - Du2 * Dv1;
        if (std::abs(Det) < 1e-12f) continue;
        const float InvDet = 1.0f / Det;

        const FVector SDir((Dv2 * E1.X - Dv1 * E2.X) * InvDet, (Dv2 * E1.Y - Dv1 * E2.Y) * InvDet, (Dv2 * E1.Z - Dv1 * E2.Z) * InvDet);
        const FVector TDir((Du1 * E2.X - Du2 * E1.X) * InvDet, (Du1 * E2.Y - Du2 * E1.Y) * InvDet, (Du1 * E2.Z - Du2 * E1.Z) * InvDet);

        Tan1[I0] = Tan1[I0] + SDir; Tan1[I1] = Tan1[I1] + SDir; Tan1[I2] = Tan1[I2] + SDir;
        Tan2[I0] = Tan2[I0] + TDir; Tan2[I1] = Tan2[I1] + TDir; Tan2[I2] = Tan2[I2] + TDir;
    }

    for (size_t v = 0; v < VertCount; ++v)
    {
        auto& Vert = LOD.Vertices[v];
        const FVector N = FVector(Vert.Normal[0], Vert.Normal[1], Vert.Normal[2]).GetSafeNormal();
        const FVector& T = Tan1[v];
        const float DotNT = FVector::DotProduct(N, T);
        FVector OrthoT = FVector(T.X - N.X * DotNT, T.Y - N.Y * DotNT, T.Z - N.Z * DotNT);
        if (OrthoT.SizeSquared() > 1e-12f)
        {
            OrthoT = OrthoT.GetSafeNormal();
            const float W = (FVector::DotProduct(FVector::CrossProduct(N, OrthoT), Tan2[v]) < 0.0f) ? -1.0f : 1.0f;
            Vert.Tangent[0] = OrthoT.X;
            Vert.Tangent[1] = OrthoT.Y;
            Vert.Tangent[2] = OrthoT.Z;
            Vert.Tangent[3] = W;
        }
        else
        {
            const FVector Ref = (std::abs(N.Z) < 0.99f) ? FVector(0.0f, 0.0f, 1.0f) : FVector(1.0f, 0.0f, 0.0f);
            OrthoT = FVector::CrossProduct(Ref, N).GetSafeNormal();
            Vert.Tangent[0] = OrthoT.X;
            Vert.Tangent[1] = OrthoT.Y;
            Vert.Tangent[2] = OrthoT.Z;
            Vert.Tangent[3] = 1.0f;
        }
    }
}
