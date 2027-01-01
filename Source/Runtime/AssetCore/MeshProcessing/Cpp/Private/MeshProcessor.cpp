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

namespace
{
    inline uint32 ExpandBits3D(uint32 v)
    {
        v = (v | (v << 16u)) & 0x030000FFu;
        v = (v | (v << 8u))  & 0x0300F00Fu;
        v = (v | (v << 4u))  & 0x030C30C3u;
        v = (v | (v << 2u))  & 0x09249249u;
        return v;
    }

    inline uint32 ComputeMortonCode3D(const float Center[3], const FBox& Bounds)
    {
        const float SpanX = std::max(1e-4f, Bounds.Max.X - Bounds.Min.X);
        const float SpanY = std::max(1e-4f, Bounds.Max.Y - Bounds.Min.Y);
        const float SpanZ = std::max(1e-4f, Bounds.Max.Z - Bounds.Min.Z);
        const float nx = std::clamp((Center[0] - Bounds.Min.X) / SpanX, 0.0f, 1.0f);
        const float ny = std::clamp((Center[1] - Bounds.Min.Y) / SpanY, 0.0f, 1.0f);
        const float nz = std::clamp((Center[2] - Bounds.Min.Z) / SpanZ, 0.0f, 1.0f);
        const uint32 xx = ExpandBits3D(static_cast<uint32>(nx * 1023.0f));
        const uint32 yy = ExpandBits3D(static_cast<uint32>(ny * 1023.0f));
        const uint32 zz = ExpandBits3D(static_cast<uint32>(nz * 1023.0f));
        return (xx << 2u) | (yy << 1u) | zz;
    }

    inline void ComputeMergedSphere(
        const TArray<FVector>& Centers,
        const TArray<float>& Radii,
        float OutCenter[3],
        float& OutRadius)
    {
        if (Centers.empty())
        {
            OutCenter[0] = OutCenter[1] = OutCenter[2] = 0.0f;
            OutRadius = 0.0f;
            return;
        }
        FVector MinP(1e30f, 1e30f, 1e30f);
        FVector MaxP(-1e30f, -1e30f, -1e30f);
        for (size_t i = 0; i < Centers.size(); ++i)
        {
            const float r = Radii[i];
            MinP.X = std::min(MinP.X, Centers[i].X - r);
            MinP.Y = std::min(MinP.Y, Centers[i].Y - r);
            MinP.Z = std::min(MinP.Z, Centers[i].Z - r);
            MaxP.X = std::max(MaxP.X, Centers[i].X + r);
            MaxP.Y = std::max(MaxP.Y, Centers[i].Y + r);
            MaxP.Z = std::max(MaxP.Z, Centers[i].Z + r);
        }
        const FVector C = (MinP + MaxP) * 0.5f;
        float MaxR = 0.0f;
        for (size_t i = 0; i < Centers.size(); ++i)
        {
            const float D = (Centers[i] - C).Size() + Radii[i];
            MaxR = std::max(MaxR, D);
        }
        OutCenter[0] = C.X;
        OutCenter[1] = C.Y;
        OutCenter[2] = C.Z;
        OutRadius = MaxR;
    }
}

void FMeshProcessor::BuildClusterDAG(FStaticMeshRenderData& RenderData, FSceneImportProgress* Progress)
{
    FClusterDAGData& DAG = RenderData.ClusterDAG;
    DAG = FClusterDAGData{};

    if (RenderData.LODs.empty()) return;
    FStaticMeshLOD& LOD0 = RenderData.LODs[0];
    if (LOD0.Vertices.empty() || LOD0.Indices.empty()) return;
    if (LOD0.Meshlets.empty())
    {
        BuildMeshlets(LOD0, Progress);
    }
    if (LOD0.Meshlets.empty()) return;

    const FBox MeshBounds = RenderData.LocalBounds.bIsValid ? RenderData.LocalBounds : ComputeBounds(LOD0);

    // 1. Seed Level 0 from LOD0 Meshlets
    DAG.Level0ClusterCount = static_cast<uint32>(LOD0.Meshlets.size());
    DAG.Clusters = LOD0.Meshlets;
    DAG.ClusterDrawIndices = LOD0.MeshletDrawIndices;
    DAG.ClusterLODInfos.resize(DAG.Clusters.size());

    TArray<uint32> CurrentLevelIndices(DAG.Clusters.size());
    for (uint32 i = 0; i < DAG.Level0ClusterCount; ++i)
    {
        const FMeshlet& ML = DAG.Clusters[i];
        FGPUClusterLODInfo& Info = DAG.ClusterLODInfos[i];
        std::memcpy(Info.LODBoundsCenter, ML.BoundsCenter, sizeof(Info.LODBoundsCenter));
        Info.LODBoundsRadius = ML.BoundsRadius;
        Info.LODError = 0.0f;
        Info.ParentLODError = 1e30f; // Will be lowered when grouped into a parent
        Info.LODLevel = 0u;
        Info.GroupID = i;
        CurrentLevelIndices[i] = i;
    }

    // 2. Iterative Multi-Level Parallel Simplification until 1 single Root Cluster remains
    uint32 Level = 1u;
    uint32 NextGroupID = DAG.Level0ClusterCount;
    constexpr uint32 MaxLevels = 12u;
    while (CurrentLevelIndices.size() > 1u && Level <= MaxLevels)
    {
        if (Progress && Progress->IsCancelled()) return;

        // UE5 Nanite-style shared-edge graph partitioning (8..16 clusters/group minimizing external boundary perimeter)
        const bool bForceFinalMerge = (CurrentLevelIndices.size() <= 8u);
        TArray<TArray<uint32>> Groups;
        if (bForceFinalMerge)
        {
            Groups.push_back(CurrentLevelIndices);
        }
        else
        {
            const uint32 NumCur = static_cast<uint32>(CurrentLevelIndices.size());
            struct FClusterEdgeEntry
            {
                uint64 EdgeKey;
                uint32 LocalCluster;
            };
            TArray<FClusterEdgeEntry> EdgeEntries;
            EdgeEntries.reserve(static_cast<size_t>(NumCur) * MaxMeshletTriangles * 3u);
            for (uint32 lc = 0; lc < NumCur; ++lc)
            {
                const FMeshlet& ML = DAG.Clusters[CurrentLevelIndices[lc]];
                const size_t Start = ML.FirstDrawIndex;
                const size_t End = std::min(Start + static_cast<size_t>(ML.TriangleCount) * 3u, DAG.ClusterDrawIndices.size());
                for (size_t i = Start; i + 2 < End; i += 3)
                {
                    const uint32 v0 = DAG.ClusterDrawIndices[i + 0];
                    const uint32 v1 = DAG.ClusterDrawIndices[i + 1];
                    const uint32 v2 = DAG.ClusterDrawIndices[i + 2];
                    auto PushEdge = [&](uint32 A, uint32 B)
                    {
                        const uint32 Lo = std::min(A, B);
                        const uint32 Hi = std::max(A, B);
                        EdgeEntries.push_back({ (static_cast<uint64>(Lo) << 32u) | static_cast<uint64>(Hi), lc });
                    };
                    PushEdge(v0, v1);
                    PushEdge(v1, v2);
                    PushEdge(v2, v0);
                }
            }
            std::sort(EdgeEntries.begin(), EdgeEntries.end(),
                [](const FClusterEdgeEntry& A, const FClusterEdgeEntry& B)
                {
                    return (A.EdgeKey != B.EdgeKey) ? (A.EdgeKey < B.EdgeKey) : (A.LocalCluster < B.LocalCluster);
                });

            // Build symmetric shared-edge adjacency (same material only)
            TArray<TArray<std::pair<uint32, uint32>>> Adj(NumCur);
            TArray<uint32> TotalDegree(NumCur, 0u);
            auto AddEdgeWeight = [&](uint32 A, uint32 B)
            {
                if (A == B) return;
                if (DAG.Clusters[CurrentLevelIndices[A]].MaterialIndex !=
                    DAG.Clusters[CurrentLevelIndices[B]].MaterialIndex) return;
                for (auto& P : Adj[A])
                {
                    if (P.first == B) { ++P.second; ++TotalDegree[A]; return; }
                }
                Adj[A].emplace_back(B, 1u);
                ++TotalDegree[A];
            };
            for (size_t i = 0; i < EdgeEntries.size();)
            {
                size_t j = i + 1;
                while (j < EdgeEntries.size() && EdgeEntries[j].EdgeKey == EdgeEntries[i].EdgeKey) ++j;
                if (j - i >= 2 && j - i <= 8)
                {
                    for (size_t a = i; a < j; ++a)
                    {
                        for (size_t b = a + 1; b < j; ++b)
                        {
                            AddEdgeWeight(EdgeEntries[a].LocalCluster, EdgeEntries[b].LocalCluster);
                            AddEdgeWeight(EdgeEntries[b].LocalCluster, EdgeEntries[a].LocalCluster);
                        }
                    }
                }
                i = j;
            }

            // Greedy region-growing: seed at lowest degree, expand maximizing (2 * sharedToGroup - totalDegree)
            TArray<uint8> Assigned(NumCur, 0u);
            uint32 AssignedCount = 0u;
            constexpr uint32 TargetGroupSize = 8u;
            constexpr uint32 MaxGroupSize = 16u;

            while (AssignedCount < NumCur)
            {
                uint32 Seed = UINT32_MAX;
                uint32 BestDeg = UINT32_MAX;
                for (uint32 lc = 0; lc < NumCur; ++lc)
                {
                    if (Assigned[lc]) continue;
                    uint32 UnassignedDeg = 0u;
                    for (const auto& P : Adj[lc])
                    {
                        if (!Assigned[P.first]) UnassignedDeg += P.second;
                    }
                    if (UnassignedDeg < BestDeg)
                    {
                        BestDeg = UnassignedDeg;
                        Seed = lc;
                    }
                }
                if (Seed == UINT32_MAX) break;

                const uint32 SeedMat = DAG.Clusters[CurrentLevelIndices[Seed]].MaterialIndex;
                TArray<uint32> LocalGroup;
                LocalGroup.push_back(Seed);
                Assigned[Seed] = 1u;
                ++AssignedCount;

                FVector Centroid(
                    DAG.Clusters[CurrentLevelIndices[Seed]].BoundsCenter[0],
                    DAG.Clusters[CurrentLevelIndices[Seed]].BoundsCenter[1],
                    DAG.Clusters[CurrentLevelIndices[Seed]].BoundsCenter[2]);

                uint32 Limit = TargetGroupSize;
                // Count remaining unassigned clusters with the same material to avoid tiny orphans
                uint32 SameMatRemain = 0u;
                for (uint32 lc = 0; lc < NumCur; ++lc)
                {
                    if (!Assigned[lc] && DAG.Clusters[CurrentLevelIndices[lc]].MaterialIndex == SeedMat) ++SameMatRemain;
                }
                if (SameMatRemain + 1u <= MaxGroupSize && SameMatRemain + 1u >= TargetGroupSize &&
                    SameMatRemain + 1u - TargetGroupSize < 4u)
                {
                    Limit = SameMatRemain + 1u;
                }

                while (LocalGroup.size() < Limit)
                {
                    uint32 BestCand = UINT32_MAX;
                    int32 BestGain = INT32_MIN;
                    float BestDistSq = 1e30f;

                    for (uint32 Member : LocalGroup)
                    {
                        for (const auto& P : Adj[Member])
                        {
                            const uint32 Cand = P.first;
                            if (Assigned[Cand]) continue;
                            uint32 SharedWithGroup = 0u;
                            for (const auto& CP : Adj[Cand])
                            {
                                if (Assigned[CP.first])
                                {
                                    for (uint32 M : LocalGroup)
                                    {
                                        if (M == CP.first) { SharedWithGroup += CP.second; break; }
                                    }
                                }
                            }
                            const int32 Gain = static_cast<int32>(2u * SharedWithGroup) - static_cast<int32>(TotalDegree[Cand]);
                            const FMeshlet& CML = DAG.Clusters[CurrentLevelIndices[Cand]];
                            const FVector CPos(CML.BoundsCenter[0], CML.BoundsCenter[1], CML.BoundsCenter[2]);
                            const float DistSq = (CPos - Centroid).SizeSquared();
                            if (Gain > BestGain || (Gain == BestGain && DistSq < BestDistSq))
                            {
                                BestGain = Gain;
                                BestDistSq = DistSq;
                                BestCand = Cand;
                            }
                        }
                    }

                    // Fallback: nearest unassigned cluster of the same material
                    if (BestCand == UINT32_MAX)
                    {
                        for (uint32 lc = 0; lc < NumCur; ++lc)
                        {
                            if (Assigned[lc]) continue;
                            const FMeshlet& CML = DAG.Clusters[CurrentLevelIndices[lc]];
                            if (CML.MaterialIndex != SeedMat) continue;
                            const FVector CPos(CML.BoundsCenter[0], CML.BoundsCenter[1], CML.BoundsCenter[2]);
                            const float DistSq = (CPos - Centroid).SizeSquared();
                            if (DistSq < BestDistSq)
                            {
                                BestDistSq = DistSq;
                                BestCand = lc;
                            }
                        }
                    }
                    if (BestCand == UINT32_MAX) break;

                    const FMeshlet& Chosen = DAG.Clusters[CurrentLevelIndices[BestCand]];
                    const float N = static_cast<float>(LocalGroup.size());
                    const float InvN = 1.0f / (N + 1.0f);
                    Centroid = (Centroid * N + FVector(Chosen.BoundsCenter[0], Chosen.BoundsCenter[1], Chosen.BoundsCenter[2])) * InvN;
                    LocalGroup.push_back(BestCand);
                    Assigned[BestCand] = 1u;
                    ++AssignedCount;
                }

                TArray<uint32> GlobalGroup;
                GlobalGroup.reserve(LocalGroup.size());
                for (uint32 lc : LocalGroup) GlobalGroup.push_back(CurrentLevelIndices[lc]);
                Groups.push_back(std::move(GlobalGroup));
            }
        }

        if (Progress)
        {
            char Msg[128]{};
            std::snprintf(Msg, sizeof(Msg), "并行简化多级 Cluster DAG (LOD %u -> %zu 组)...", Level, Groups.size());
            Progress->UpdateStageFraction(ESceneImportStage::GeneratingLODs, 0.5f, Level, MaxLevels, Msg);
        }

        struct FGroupResult
        {
            TArray<FMeshlet> NewClusters;
            TArray<uint32> NewDrawIndices;
            float GroupError = 0.0f;
            float GroupBoundsCenter[3]{};
            float GroupBoundsRadius = 0.0f;
            uint32 GroupID = 0;
        };
        TArray<FGroupResult> GroupResults(Groups.size());

        const uint32 GroupCount = static_cast<uint32>(Groups.size());
        FTaskGraph::Get().ParallelFor(GroupCount, [&](uint32 GIdx)
        {
            const TArray<uint32>& G = Groups[GIdx];
            FGroupResult& Res = GroupResults[GIdx];
            Res.GroupID = NextGroupID + GIdx;

            TArray<uint32> MergedIndices;
            TArray<FVector> ChildCenters;
            TArray<float> ChildRadii;
            float MaxChildErr = 0.0f;
            const uint32 GroupMat = DAG.Clusters[G[0]].MaterialIndex;

            for (uint32 CIdx : G)
            {
                const FMeshlet& ML = DAG.Clusters[CIdx];
                const FGPUClusterLODInfo& Info = DAG.ClusterLODInfos[CIdx];
                ChildCenters.emplace_back(ML.BoundsCenter[0], ML.BoundsCenter[1], ML.BoundsCenter[2]);
                ChildRadii.push_back(ML.BoundsRadius);
                MaxChildErr = std::max(MaxChildErr, Info.LODError);
                const size_t Start = ML.FirstDrawIndex;
                const size_t Count = static_cast<size_t>(ML.TriangleCount) * 3u;
                if (Start + Count <= DAG.ClusterDrawIndices.size())
                {
                    MergedIndices.insert(MergedIndices.end(),
                        DAG.ClusterDrawIndices.begin() + Start,
                        DAG.ClusterDrawIndices.begin() + Start + Count);
                }
            }
            ComputeMergedSphere(ChildCenters, ChildRadii, Res.GroupBoundsCenter, Res.GroupBoundsRadius);

            if (MergedIndices.size() < 3u) return;

            const size_t MaxTriIdx = static_cast<size_t>(MaxMeshletTriangles) * 3u;
            const size_t TargetCount = bForceFinalMerge
                ? std::min(MergedIndices.size(), MaxTriIdx)
                : std::max<size_t>(3u, MergedIndices.size() / 2u);

            TArray<uint32> Simplified(MergedIndices.size());
            float SimplifyErr = 0.0f;
            size_t ActualIdx = meshopt_simplify(
                Simplified.data(),
                MergedIndices.data(),
                MergedIndices.size(),
                &LOD0.Vertices[0].Position[0],
                LOD0.Vertices.size(),
                sizeof(FStaticMeshVertex),
                TargetCount,
                bForceFinalMerge ? 1.0f : 0.05f,
                bForceFinalMerge ? 0u : meshopt_SimplifyLockBorder,
                &SimplifyErr);
            if (bForceFinalMerge && ActualIdx > MaxTriIdx)
            {
                // Ensure the root ALWAYS collapses to <= 1 cluster
                ActualIdx = MaxTriIdx;
                Simplified.assign(Simplified.begin(), Simplified.begin() + ActualIdx);
            }
            else
            {
                Simplified.resize(ActualIdx);
            }
            if (Simplified.size() < 3u)
            {
                Simplified = MergedIndices;
            }
            Res.GroupError = std::max(MaxChildErr + 1e-4f, SimplifyErr * std::max(Res.GroupBoundsRadius, 1.0f));

            const size_t MaxML = meshopt_buildMeshletsBound(Simplified.size(), MaxMeshletVertices, MaxMeshletTriangles);
            TArray<meshopt_Meshlet> RawML(MaxML);
            TArray<uint32> MLVerts(MaxML * MaxMeshletVertices);
            TArray<uint8> MLTris(MaxML * MaxMeshletTriangles * 3u);
            const size_t MLCount = meshopt_buildMeshlets(
                RawML.data(), MLVerts.data(), MLTris.data(),
                Simplified.data(), Simplified.size(),
                &LOD0.Vertices[0].Position[0], LOD0.Vertices.size(), sizeof(FStaticMeshVertex),
                MaxMeshletVertices, MaxMeshletTriangles, 0.5f);
            RawML.resize(MLCount);

            // If we are forcing the final root merge and meshopt returned >1 cluster, pack into 1 cluster
            const size_t EmitCount = (bForceFinalMerge && GroupCount == 1u && MLCount > 1u) ? 1u : MLCount;
            for (size_t m = 0; m < EmitCount; ++m)
            {
                const auto& RM = RawML[m];
                FMeshlet OutML{};
                std::memcpy(OutML.BoundsCenter, Res.GroupBoundsCenter, sizeof(OutML.BoundsCenter));
                OutML.BoundsRadius = Res.GroupBoundsRadius;
                OutML.ConeCutoff = 1.0f; // Conservative disable for merged LOD parents
                OutML.FirstDrawIndex = static_cast<uint32>(Res.NewDrawIndices.size());
                OutML.MaterialIndex = GroupMat;
                if (bForceFinalMerge && GroupCount == 1u && MLCount > 1u)
                {
                    const size_t Cnt = std::min<size_t>(Simplified.size(), 60u); // <= 20 tris (<= 60 verts)
                    Res.NewDrawIndices.insert(Res.NewDrawIndices.end(), Simplified.begin(), Simplified.begin() + Cnt);
                    OutML.VertexCount = static_cast<uint32>(Cnt);
                    OutML.TriangleCount = static_cast<uint32>(Cnt / 3u);
                }
                else
                {
                    const meshopt_Bounds B = meshopt_computeMeshletBounds(
                        &MLVerts[RM.vertex_offset], &MLTris[RM.triangle_offset], RM.triangle_count,
                        &LOD0.Vertices[0].Position[0], LOD0.Vertices.size(), sizeof(FStaticMeshVertex));
                    std::memcpy(OutML.BoundsCenter, B.center, sizeof(OutML.BoundsCenter));
                    OutML.BoundsRadius = B.radius;
                    OutML.VertexCount = RM.vertex_count;
                    OutML.TriangleCount = RM.triangle_count;
                    for (uint32 t = 0; t < RM.triangle_count * 3u; ++t)
                    {
                        const uint8 LocalV = MLTris[RM.triangle_offset + t];
                        Res.NewDrawIndices.push_back(MLVerts[RM.vertex_offset + LocalV]);
                    }
                }
                Res.NewClusters.push_back(OutML);
            }
        });

        NextGroupID += GroupCount;
        TArray<uint32> NextLevelIndices;
        for (uint32 GIdx = 0; GIdx < GroupCount; ++GIdx)
        {
            const auto& Res = GroupResults[GIdx];
            if (Res.NewClusters.empty()) continue;

            // Stamp ParentLODError & shared LODBounds onto children in this group
            for (uint32 CIdx : Groups[GIdx])
            {
                FGPUClusterLODInfo& ChildInfo = DAG.ClusterLODInfos[CIdx];
                ChildInfo.ParentLODError = Res.GroupError;
                std::memcpy(ChildInfo.LODBoundsCenter, Res.GroupBoundsCenter, sizeof(ChildInfo.LODBoundsCenter));
                ChildInfo.LODBoundsRadius = Res.GroupBoundsRadius;
                ChildInfo.GroupID = Res.GroupID;
            }

            const uint32 BaseDrawIdx = static_cast<uint32>(DAG.ClusterDrawIndices.size());
            DAG.ClusterDrawIndices.insert(DAG.ClusterDrawIndices.end(), Res.NewDrawIndices.begin(), Res.NewDrawIndices.end());
            for (FMeshlet ML : Res.NewClusters)
            {
                ML.FirstDrawIndex += BaseDrawIdx;
                const uint32 NewIdx = static_cast<uint32>(DAG.Clusters.size());
                DAG.Clusters.push_back(ML);

                FGPUClusterLODInfo ParentInfo{};
                std::memcpy(ParentInfo.LODBoundsCenter, Res.GroupBoundsCenter, sizeof(ParentInfo.LODBoundsCenter));
                ParentInfo.LODBoundsRadius = Res.GroupBoundsRadius;
                ParentInfo.LODError = Res.GroupError;
                ParentInfo.ParentLODError = 1e30f; // Root sentinel until grouped in next level
                ParentInfo.LODLevel = Level;
                ParentInfo.GroupID = Res.GroupID;
                DAG.ClusterLODInfos.push_back(ParentInfo);
                NextLevelIndices.push_back(NewIdx);
            }
        }

        if (NextLevelIndices.empty() || NextLevelIndices.size() >= CurrentLevelIndices.size())
        {
            break;
        }
        DAG.MaxLODLevel = Level;
        CurrentLevelIndices = std::move(NextLevelIndices);
        ++Level;
    }

    // 3. Build Bottom-Up 4-ary BVH over ALL DAG Clusters (ordered so Root is at BVHNodes[0])
    const uint32 TotalClusters = static_cast<uint32>(DAG.Clusters.size());
    TArray<FGPUBVHNode> TempNodes;
    TArray<uint32> CurNodeLevel;
    for (uint32 i = 0; i < TotalClusters; i += 4u)
    {
        const uint32 Count = std::min(4u, TotalClusters - i);
        TArray<FVector> Centers;
        TArray<float> Radii;
        float MinErr = 1e30f;
        float MaxParentErr = 0.0f;
        for (uint32 k = 0; k < Count; ++k)
        {
            const FMeshlet& ML = DAG.Clusters[i + k];
            const FGPUClusterLODInfo& Info = DAG.ClusterLODInfos[i + k];
            Centers.emplace_back(ML.BoundsCenter[0], ML.BoundsCenter[1], ML.BoundsCenter[2]);
            Radii.push_back(ML.BoundsRadius);
            MinErr = std::min(MinErr, Info.LODError);
            MaxParentErr = std::max(MaxParentErr, Info.ParentLODError);
        }
        FGPUBVHNode Leaf{};
        ComputeMergedSphere(Centers, Radii, Leaf.BoundsCenter, Leaf.BoundsRadius);
        std::memcpy(Leaf.LODBoundsCenter, Leaf.BoundsCenter, sizeof(Leaf.LODBoundsCenter));
        Leaf.LODBoundsRadius = Leaf.BoundsRadius;
        Leaf.MinLODError = MinErr;
        Leaf.MaxParentLODError = MaxParentErr;
        Leaf.ChildOffset = i;
        Leaf.ChildCount = Count | 0x80000000u; // Leaf bit
        Leaf.Level = 0u;
        CurNodeLevel.push_back(static_cast<uint32>(TempNodes.size()));
        TempNodes.push_back(Leaf);
    }

    uint32 BVHLevel = 1u;
    while (CurNodeLevel.size() > 1u)
    {
        TArray<uint32> NextNodeLevel;
        for (size_t i = 0; i < CurNodeLevel.size(); i += 4u)
        {
            const uint32 Count = static_cast<uint32>(std::min<size_t>(4u, CurNodeLevel.size() - i));
            TArray<FVector> Centers;
            TArray<float> Radii;
            float MinErr = 1e30f;
            float MaxParentErr = 0.0f;
            for (uint32 k = 0; k < Count; ++k)
            {
                const FGPUBVHNode& C = TempNodes[CurNodeLevel[i + k]];
                Centers.emplace_back(C.BoundsCenter[0], C.BoundsCenter[1], C.BoundsCenter[2]);
                Radii.push_back(C.BoundsRadius);
                MinErr = std::min(MinErr, C.MinLODError);
                MaxParentErr = std::max(MaxParentErr, C.MaxParentLODError);
            }
            FGPUBVHNode Node{};
            ComputeMergedSphere(Centers, Radii, Node.BoundsCenter, Node.BoundsRadius);
            std::memcpy(Node.LODBoundsCenter, Node.BoundsCenter, sizeof(Node.LODBoundsCenter));
            Node.LODBoundsRadius = Node.BoundsRadius;
            Node.MinLODError = MinErr;
            Node.MaxParentLODError = MaxParentErr;
            Node.ChildOffset = CurNodeLevel[i]; // Contiguous children in TempNodes
            Node.ChildCount = Count;
            Node.Level = BVHLevel;
            NextNodeLevel.push_back(static_cast<uint32>(TempNodes.size()));
            TempNodes.push_back(Node);
        }
        CurNodeLevel = std::move(NextNodeLevel);
        ++BVHLevel;
    }

    // Reorder so Root is strictly at BVHNodes[0] (reverse TempNodes and fix internal ChildOffset)
    const uint32 NodeCount = static_cast<uint32>(TempNodes.size());
    DAG.BVHNodes.resize(NodeCount);
    for (uint32 i = 0; i < NodeCount; ++i)
    {
        FGPUBVHNode N = TempNodes[NodeCount - 1u - i];
        if ((N.ChildCount & 0x80000000u) == 0u)
        {
            const uint32 Cnt = N.ChildCount & 0x7FFFFFFFu;
            const uint32 OldFirst = N.ChildOffset;
            const uint32 OldLast = OldFirst + Cnt - 1u;
            N.ChildOffset = NodeCount - 1u - OldLast;
        }
        DAG.BVHNodes[i] = N;
    }
}
