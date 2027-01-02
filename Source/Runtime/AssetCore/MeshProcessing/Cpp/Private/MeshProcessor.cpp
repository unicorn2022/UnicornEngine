#include "MeshProcessor.h"
#include "HAL/TaskGraph.h"
#include <meshoptimizer.h>
#include <algorithm>
#include <atomic>
#include <chrono>
#include <cmath>
#include <cstdio>
#include <cstring>

namespace
{
    struct FLocalSimplifyVertex
    {
        float Position[3]{};
        float Attributes[5]{}; // Normal[3], UV[2] (drops 4x zero-weight Tangent floats)
    };

    inline size_t NextPow2Size(size_t N)
    {
        size_t Cap = 64u;
        while (Cap < N)
        {
            Cap <<= 1u;
        }
        return Cap;
    }

    struct FCompactVertexTable
    {
        TArray<uint32> GlobalKeys;
        TArray<uint32> LocalVals;
        size_t Mask = 0;

        void Reset(size_t ExpectedIndices)
        {
            const size_t Cap = NextPow2Size(ExpectedIndices * 2u);
            GlobalKeys.assign(Cap, UINT32_MAX);
            LocalVals.assign(Cap, 0u);
            Mask = Cap - 1u;
        }

        static uint32 HashU32(uint32 X)
        {
            X ^= X >> 16u;
            X *= 0x7FEB352Du;
            X ^= X >> 15u;
            X *= 0x846CA68Bu;
            X ^= X >> 16u;
            return X;
        }

        uint32 FindOrAdd(uint32 GlobalIdx, uint32 NextLocalId, bool& bInserted)
        {
            size_t Slot = static_cast<size_t>(HashU32(GlobalIdx)) & Mask;
            while (true)
            {
                const uint32 Key = GlobalKeys[Slot];
                if (Key == GlobalIdx)
                {
                    bInserted = false;
                    return LocalVals[Slot];
                }
                if (Key == UINT32_MAX)
                {
                    GlobalKeys[Slot] = GlobalIdx;
                    LocalVals[Slot] = NextLocalId;
                    bInserted = true;
                    return NextLocalId;
                }
                Slot = (Slot + 1u) & Mask;
            }
        }
    };

    inline uint64 SplitMix64(uint64 X)
    {
        X += 0x9E3779B97F4A7C15ull;
        X = (X ^ (X >> 30u)) * 0xBF58476D1CE4E5B9ull;
        X = (X ^ (X >> 27u)) * 0x94D049BB133111EBull;
        return X ^ (X >> 31u);
    }

    inline uint32 CanonicalFloatBits(float V)
    {
        if (V == 0.0f) return 0u; // Canonicalize -0.0f to +0.0f
        uint32 Bits = 0u;
        std::memcpy(&Bits, &V, sizeof(Bits));
        return Bits;
    }

    struct FPositionWeldTable
    {
        struct FEntry
        {
            uint32 Px = 0u;
            uint32 Py = 0u;
            uint32 Pz = 0u;
            uint32 WeldedID = UINT32_MAX;
        };

        TArray<FEntry> Entries;
        size_t Mask = 0;
        size_t Count = 0;

        void Reset(size_t ExpectedUniquePositions)
        {
            const size_t Cap = NextPow2Size(std::max<size_t>(64u, ExpectedUniquePositions * 2u));
            Entries.assign(Cap, FEntry{});
            Mask = Cap - 1u;
            Count = 0u;
        }

        void Grow()
        {
            TArray<FEntry> OldEntries = std::move(Entries);
            const size_t NewCap = OldEntries.size() * 2u;
            Entries.assign(NewCap, FEntry{});
            Mask = NewCap - 1u;
            for (const FEntry& E : OldEntries)
            {
                if (E.WeldedID == UINT32_MAX) continue;
                const uint64 H = SplitMix64(
                    static_cast<uint64>(E.Px) ^
                    SplitMix64(static_cast<uint64>(E.Py) ^ SplitMix64(static_cast<uint64>(E.Pz))));
                size_t Slot = static_cast<size_t>(H) & Mask;
                while (Entries[Slot].WeldedID != UINT32_MAX)
                {
                    Slot = (Slot + 1u) & Mask;
                }
                Entries[Slot] = E;
            }
        }

        uint32 FindOrAdd(const float P[3], uint32 NextWeldedId, bool& bInserted)
        {
            if ((Count + 1u) * 2u >= Entries.size())
            {
                Grow();
            }
            const uint32 Bx = CanonicalFloatBits(P[0]);
            const uint32 By = CanonicalFloatBits(P[1]);
            const uint32 Bz = CanonicalFloatBits(P[2]);
            const uint64 H = SplitMix64(
                static_cast<uint64>(Bx) ^
                SplitMix64(static_cast<uint64>(By) ^ SplitMix64(static_cast<uint64>(Bz))));
            size_t Slot = static_cast<size_t>(H) & Mask;
            while (true)
            {
                FEntry& E = Entries[Slot];
                if (E.WeldedID == UINT32_MAX)
                {
                    E.Px = Bx;
                    E.Py = By;
                    E.Pz = Bz;
                    E.WeldedID = NextWeldedId;
                    ++Count;
                    bInserted = true;
                    return NextWeldedId;
                }
                if (E.Px == Bx && E.Py == By && E.Pz == Bz)
                {
                    bInserted = false;
                    return E.WeldedID;
                }
                Slot = (Slot + 1u) & Mask;
            }
        }
    };

    inline bool ComputeSectionVertexSpan(
        const uint32* Indices,
        size_t IndexCount,
        size_t TotalVerts,
        uint32& OutMinVert,
        uint32& OutMaxVert)
    {
        if (IndexCount == 0 || TotalVerts == 0)
        {
            OutMinVert = 0u;
            OutMaxVert = 0u;
            return false;
        }
        uint32 MinV = UINT32_MAX;
        uint32 MaxV = 0u;
        for (size_t i = 0; i < IndexCount; ++i)
        {
            const uint32 V = Indices[i];
            if (V >= TotalVerts)
            {
                return false;
            }
            MinV = std::min(MinV, V);
            MaxV = std::max(MaxV, V);
        }
        OutMinVert = MinV;
        OutMaxVert = MaxV;
        return MaxV >= MinV;
    }

    inline void BuildCompactPositions(
        const uint32* SrcIndices,
        size_t IndexCount,
        const FStaticMeshVertex* Vertices,
        TArray<uint32>& OutLocalIndices,
        TArray<uint32>& OutLocalToGlobal,
        TArray<float>& OutLocalPositions)
    {
        FCompactVertexTable Table;
        Table.Reset(IndexCount);
        OutLocalIndices.resize(IndexCount);
        OutLocalToGlobal.clear();
        OutLocalPositions.clear();
        OutLocalToGlobal.reserve(std::min<size_t>(IndexCount, 4096u));
        OutLocalPositions.reserve(std::min<size_t>(IndexCount, 4096u) * 3u);

        for (size_t i = 0; i < IndexCount; ++i)
        {
            const uint32 GlobalIdx = SrcIndices[i];
            bool bInserted = false;
            const uint32 LocalIdx = Table.FindOrAdd(GlobalIdx, static_cast<uint32>(OutLocalToGlobal.size()), bInserted);
            if (bInserted)
            {
                OutLocalToGlobal.push_back(GlobalIdx);
                const float* P = Vertices[GlobalIdx].Position;
                OutLocalPositions.push_back(P[0]);
                OutLocalPositions.push_back(P[1]);
                OutLocalPositions.push_back(P[2]);
            }
            OutLocalIndices[i] = LocalIdx;
        }
    }
}

void FMeshProcessor::OptimizeLOD(FStaticMeshLOD& LOD, FSceneImportProgress* Progress)
{
    if (LOD.Vertices.empty() || LOD.Indices.empty())
    {
        return;
    }

    const uint32 SectionCount = static_cast<uint32>(LOD.Sections.size());
    const size_t TotalVerts = LOD.Vertices.size();
    std::atomic<uint32> CompletedSections{ 0 };

    // Optimize vertex cache & overdraw per section in parallel using local vertex slice or compact remap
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
            uint32 MinVert = 0u, MaxVert = 0u;
            const bool bHasSpan = ComputeSectionVertexSpan(SecIndices, Sec.IndexCount, TotalVerts, MinVert, MaxVert);
            const size_t Span = bHasSpan ? (static_cast<size_t>(MaxVert) - static_cast<size_t>(MinVert) + 1u) : TotalVerts;
            const size_t ContigThreshold = std::max<size_t>(4096u, static_cast<size_t>(Sec.IndexCount) * 2u);

            if (bHasSpan && Span < TotalVerts && Span <= ContigThreshold)
            {
                // Fast zero-copy offset path for contiguous per-material vertex slices
                for (uint32 i = 0; i < Sec.IndexCount; ++i) SecIndices[i] -= MinVert;
                meshopt_optimizeVertexCache(SecIndices, SecIndices, Sec.IndexCount, Span);
                meshopt_optimizeOverdraw(SecIndices, SecIndices, Sec.IndexCount,
                    &LOD.Vertices[MinVert].Position[0], Span, sizeof(FStaticMeshVertex), 1.05f);
                for (uint32 i = 0; i < Sec.IndexCount; ++i) SecIndices[i] += MinVert;
            }
            else if (bHasSpan && Span < TotalVerts)
            {
                // Compact sparse fallback for interleaved vertex ranges
                TArray<uint32> LocalIndices;
                TArray<uint32> LocalToGlobal;
                TArray<float> LocalPositions;
                BuildCompactPositions(SecIndices, Sec.IndexCount, LOD.Vertices.data(),
                    LocalIndices, LocalToGlobal, LocalPositions);
                const size_t LocalVertCount = LocalToGlobal.size();
                meshopt_optimizeVertexCache(LocalIndices.data(), LocalIndices.data(), Sec.IndexCount, LocalVertCount);
                meshopt_optimizeOverdraw(LocalIndices.data(), LocalIndices.data(), Sec.IndexCount,
                    LocalPositions.data(), LocalVertCount, sizeof(float) * 3u, 1.05f);
                for (uint32 i = 0; i < Sec.IndexCount; ++i) SecIndices[i] = LocalToGlobal[LocalIndices[i]];
            }
            else if (bHasSpan)
            {
                meshopt_optimizeVertexCache(SecIndices, SecIndices, Sec.IndexCount, TotalVerts);
                meshopt_optimizeOverdraw(SecIndices, SecIndices, Sec.IndexCount,
                    &LOD.Vertices[0].Position[0], TotalVerts, sizeof(FStaticMeshVertex), 1.05f);
            }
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
    const auto BuildStart = std::chrono::steady_clock::now();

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
    const size_t TotalVerts = LOD.Vertices.size();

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

        const uint32* SecIndices = LOD.Indices.data() + Sec.FirstIndex;
        uint32 MinVert = 0u, MaxVert = 0u;
        const bool bHasSpan = ComputeSectionVertexSpan(SecIndices, Sec.IndexCount, TotalVerts, MinVert, MaxVert);
        const size_t Span = bHasSpan ? (static_cast<size_t>(MaxVert) - static_cast<size_t>(MinVert) + 1u) : TotalVerts;
        const size_t ContigThreshold = std::max<size_t>(4096u, static_cast<size_t>(Sec.IndexCount) * 2u);

        const uint32* MeshletInputIndices = SecIndices;
        const float* PosPtr = &LOD.Vertices[0].Position[0];
        size_t PosVertCount = TotalVerts;
        size_t PosStride = sizeof(FStaticMeshVertex);
        uint32 VertexOffsetBase = 0u;
        bool bUseSparseMap = false;
        TArray<uint32> LocalIndices;
        TArray<uint32> LocalToGlobal;
        TArray<float> LocalPositions;

        if (bHasSpan && Span < TotalVerts && Span <= ContigThreshold)
        {
            LocalIndices.resize(Sec.IndexCount);
            for (uint32 i = 0; i < Sec.IndexCount; ++i) LocalIndices[i] = SecIndices[i] - MinVert;
            MeshletInputIndices = LocalIndices.data();
            PosPtr = &LOD.Vertices[MinVert].Position[0];
            PosVertCount = Span;
            PosStride = sizeof(FStaticMeshVertex);
            VertexOffsetBase = MinVert;
        }
        else if (bHasSpan && Span < TotalVerts)
        {
            BuildCompactPositions(SecIndices, Sec.IndexCount, LOD.Vertices.data(),
                LocalIndices, LocalToGlobal, LocalPositions);
            MeshletInputIndices = LocalIndices.data();
            PosPtr = LocalPositions.data();
            PosVertCount = LocalToGlobal.size();
            PosStride = sizeof(float) * 3u;
            bUseSparseMap = true;
        }

        const size_t MaxMeshlets = meshopt_buildMeshletsBound(Sec.IndexCount, MaxMeshletVertices, MaxMeshletTriangles);
        TArray<meshopt_Meshlet> RawMeshlets(MaxMeshlets);
        TArray<uint32> SecMeshletVertices(MaxMeshlets * MaxMeshletVertices);
        TArray<uint8> SecMeshletTriangles(MaxMeshlets * MaxMeshletTriangles * 3);

        const size_t MeshletCount = meshopt_buildMeshlets(
            RawMeshlets.data(),
            SecMeshletVertices.data(),
            SecMeshletTriangles.data(),
            MeshletInputIndices,
            Sec.IndexCount,
            PosPtr,
            PosVertCount,
            PosStride,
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
                    PosPtr,
                    PosVertCount,
                    PosStride);

                const uint32 LocalDrawIdx = static_cast<uint32>(Dst.MeshletDrawIndices.size());
                Dst.MeshletDrawIndices.reserve(LocalDrawIdx + RM.triangle_count * 3);
                if (bUseSparseMap)
                {
                    for (uint32 T = 0; T < RM.triangle_count * 3; ++T)
                    {
                        Dst.MeshletDrawIndices.push_back(LocalToGlobal[MLVerts[MLTris[T]]]);
                    }
                }
                else
                {
                    for (uint32 T = 0; T < RM.triangle_count * 3; ++T)
                    {
                        Dst.MeshletDrawIndices.push_back(MLVerts[MLTris[T]] + VertexOffsetBase);
                    }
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

            // Remap MeshletVertices back to global LOD.Vertices index space after computing bounds
            if (bUseSparseMap)
            {
                for (uint32& V : Dst.MeshletVertices) V = LocalToGlobal[V];
            }
            else if (VertexOffsetBase != 0u)
            {
                for (uint32& V : Dst.MeshletVertices) V += VertexOffsetBase;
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

    if (LOD.Meshlets.size() >= 1000u)
    {
        const double ElapsedMs = std::chrono::duration<double, std::milli>(std::chrono::steady_clock::now() - BuildStart).count();
        UNICORN_LOG(LogAssetCore, Display, "BuildMeshlets 完成 (%.2f ms): %zu 簇, %u 材质段",
            ElapsedMs, LOD.Meshlets.size(), SectionCount);
    }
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
    const auto TotalStart = std::chrono::steady_clock::now();
    double PartitionMsAcc = 0.0;
    double SimplifyMsAcc = 0.0;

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
    (void)MeshBounds;
    const size_t TotalLOD0Verts = LOD0.Vertices.size();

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
        std::memcpy(Info.SelfLODBoundsCenter, ML.BoundsCenter, sizeof(Info.SelfLODBoundsCenter));
        Info.SelfLODBoundsRadius = ML.BoundsRadius;
        std::memcpy(Info.ParentLODBoundsCenter, ML.BoundsCenter, sizeof(Info.ParentLODBoundsCenter));
        Info.ParentLODBoundsRadius = ML.BoundsRadius;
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

        const auto PartStart = std::chrono::steady_clock::now();

        // Partition strictly per MaterialIndex so clusters of different materials are NEVER merged.
        // Materials with only 1 cluster left stay as per-material DAG roots (ParentLODError = 1e30f).
        TMap<uint32, TArray<uint32>> ClustersByMaterial;
        for (uint32 CIdx : CurrentLevelIndices)
        {
            ClustersByMaterial[DAG.Clusters[CIdx].MaterialIndex].push_back(CIdx);
        }

        // Flatten into a deterministic material-index-sorted list for parallel partitioning
        TArray<std::pair<uint32, TArray<uint32>>> MatBuckets;
        MatBuckets.reserve(ClustersByMaterial.size());
        for (auto& MatPair : ClustersByMaterial)
        {
            if (MatPair.second.size() > 1u)
            {
                MatBuckets.emplace_back(MatPair.first, std::move(MatPair.second));
            }
        }
        std::sort(MatBuckets.begin(), MatBuckets.end(),
            [](const auto& A, const auto& B) { return A.first < B.first; });

        const uint32 MatBucketCount = static_cast<uint32>(MatBuckets.size());
        TArray<TArray<TArray<uint32>>> PerMatGroups(MatBucketCount);

        FTaskGraph::Get().ParallelFor(MatBucketCount, [&](uint32 MIdx)
        {
            if (Progress && Progress->IsCancelled()) return;

            TArray<uint32>& MatClusters = MatBuckets[MIdx].second;
            const uint32 NumCur = static_cast<uint32>(MatClusters.size());
            if (NumCur <= 1u) return;

            auto& OutMatGroups = PerMatGroups[MIdx];
            if (NumCur <= 8u)
            {
                OutMatGroups.push_back(std::move(MatClusters));
                return;
            }

            // Build per-material compact position-welded vertex table & unique index lists for meshopt_partitionClusters
            // (avoids passing full-scene vertex_count and welds across UV/normal seams for better connectivity)
            size_t TotalMatIndices = 0u;
            TArray<uint32> ValidMatClusters;
            ValidMatClusters.reserve(NumCur);
            for (uint32 CIdx : MatClusters)
            {
                const FMeshlet& ML = DAG.Clusters[CIdx];
                const size_t Start = ML.FirstDrawIndex;
                const size_t Count = static_cast<size_t>(ML.TriangleCount) * 3u;
                if (Count > 0u && Start + Count <= DAG.ClusterDrawIndices.size())
                {
                    ValidMatClusters.push_back(CIdx);
                    TotalMatIndices += Count;
                }
            }
            const uint32 ValidCount = static_cast<uint32>(ValidMatClusters.size());
            if (ValidCount <= 1u) return;
            if (ValidCount <= 8u)
            {
                OutMatGroups.push_back(std::move(ValidMatClusters));
                return;
            }

            FPositionWeldTable WeldTable;
            WeldTable.Reset(std::max<size_t>(64u, TotalMatIndices / 4u));
            TArray<float> MatPositions;
            MatPositions.reserve(std::max<size_t>(64u, TotalMatIndices / 4u) * 3u);
            TArray<uint32> VisitStamp;
            VisitStamp.reserve(std::max<size_t>(64u, TotalMatIndices / 4u));

            TArray<unsigned int> ClusterIndices;
            ClusterIndices.reserve(std::max<size_t>(64u, TotalMatIndices / 2u));
            TArray<unsigned int> ClusterIndexCounts;
            ClusterIndexCounts.reserve(ValidCount);
            TArray<uint32> NonEmptyClusters;
            NonEmptyClusters.reserve(ValidCount);

            uint32 MatPosCount = 0u;
            for (uint32 lc = 0; lc < ValidCount; ++lc)
            {
                const uint32 CIdx = ValidMatClusters[lc];
                const FMeshlet& ML = DAG.Clusters[CIdx];
                const size_t Start = ML.FirstDrawIndex;
                const size_t End = std::min(Start + static_cast<size_t>(ML.TriangleCount) * 3u, DAG.ClusterDrawIndices.size());
                const uint32 Stamp = lc + 1u;
                unsigned int UniqueInCluster = 0u;

                for (size_t i = Start; i < End; ++i)
                {
                    const uint32 GlobalIdx = DAG.ClusterDrawIndices[i];
                    if (GlobalIdx >= TotalLOD0Verts) continue;
                    const float* P = LOD0.Vertices[GlobalIdx].Position;
                    bool bInserted = false;
                    const uint32 WeldedID = WeldTable.FindOrAdd(P, MatPosCount, bInserted);
                    if (bInserted)
                    {
                        ++MatPosCount;
                        MatPositions.push_back(P[0]);
                        MatPositions.push_back(P[1]);
                        MatPositions.push_back(P[2]);
                        VisitStamp.push_back(0u);
                    }
                    if (VisitStamp[WeldedID] != Stamp)
                    {
                        VisitStamp[WeldedID] = Stamp;
                        ClusterIndices.push_back(WeldedID);
                        ++UniqueInCluster;
                    }
                }
                if (UniqueInCluster > 0u)
                {
                    NonEmptyClusters.push_back(CIdx);
                    ClusterIndexCounts.push_back(UniqueInCluster);
                }
            }

            const uint32 PartInputCount = static_cast<uint32>(NonEmptyClusters.size());
            if (PartInputCount <= 1u) return;
            if (PartInputCount <= 8u)
            {
                OutMatGroups.push_back(std::move(NonEmptyClusters));
                return;
            }

            TArray<unsigned int> Partitions(PartInputCount, 0u);
            constexpr size_t TargetPartitionSize = 8u;
            const size_t PartitionCount = meshopt_partitionClusters(
                Partitions.data(),
                ClusterIndices.data(),
                ClusterIndices.size(),
                ClusterIndexCounts.data(),
                PartInputCount,
                MatPositions.data(),
                MatPosCount,
                sizeof(float) * 3u,
                TargetPartitionSize);

            TArray<TArray<uint32>> PartGroups(PartitionCount);
            for (uint32 lc = 0; lc < PartInputCount; ++lc)
            {
                const uint32 PID = Partitions[lc];
                if (PID < PartitionCount)
                {
                    PartGroups[PID].push_back(NonEmptyClusters[lc]);
                }
            }

            // Merge any singleton partition into the nearest non-empty partition (preferring size < 16)
            // so no lone cluster is stranded while siblings exist within the same material.
            size_t NonEmptyPartCount = 0u;
            for (const auto& PG : PartGroups)
            {
                if (!PG.empty()) ++NonEmptyPartCount;
            }
            if (NonEmptyPartCount > 1u)
            {
                for (size_t p = 0; p < PartitionCount; ++p)
                {
                    if (PartGroups[p].size() != 1u) continue;
                    const uint32 LoneCIdx = PartGroups[p][0];
                    const float* LP = DAG.Clusters[LoneCIdx].BoundsCenter;
                    const FVector LonePos(LP[0], LP[1], LP[2]);

                    size_t BestTarget = PartitionCount;
                    float BestDistSq = 1e30f;
                    size_t BestSmallTarget = PartitionCount;
                    size_t BestSmallSize = SIZE_MAX;

                    for (size_t q = 0; q < PartitionCount; ++q)
                    {
                        if (q == p || PartGroups[q].empty()) continue;
                        if (PartGroups[q].size() < BestSmallSize)
                        {
                            BestSmallSize = PartGroups[q].size();
                            BestSmallTarget = q;
                        }
                        if (PartGroups[q].size() < 16u)
                        {
                            const float* TP = DAG.Clusters[PartGroups[q][0]].BoundsCenter;
                            const float D2 = (FVector(TP[0], TP[1], TP[2]) - LonePos).SizeSquared();
                            if (D2 < BestDistSq)
                            {
                                BestDistSq = D2;
                                BestTarget = q;
                            }
                        }
                    }
                    const size_t Target = (BestTarget < PartitionCount) ? BestTarget : BestSmallTarget;
                    if (Target < PartitionCount)
                    {
                        PartGroups[Target].push_back(LoneCIdx);
                        PartGroups[p].clear();
                    }
                }
            }

            for (auto& PG : PartGroups)
            {
                if (!PG.empty())
                {
                    OutMatGroups.push_back(std::move(PG));
                }
            }
        });

        if (Progress && Progress->IsCancelled()) return;

        TArray<TArray<uint32>> Groups;
        size_t TotalGroups = 0u;
        for (const auto& MG : PerMatGroups) TotalGroups += MG.size();
        Groups.reserve(TotalGroups);
        for (auto& MG : PerMatGroups)
        {
            for (auto& G : MG) Groups.push_back(std::move(G));
        }

        PartitionMsAcc += std::chrono::duration<double, std::milli>(std::chrono::steady_clock::now() - PartStart).count();

        if (Groups.empty())
        {
            break;
        }

        const float LevelBase = 1.0f - std::pow(0.5f, static_cast<float>(Level - 1u));
        const float LevelSpan = std::pow(0.5f, static_cast<float>(Level));
        if (Progress)
        {
            char Msg[128]{};
            std::snprintf(Msg, sizeof(Msg), "并行简化多级 Cluster DAG (LOD %u -> %zu 组)...", Level, Groups.size());
            Progress->UpdateStageFraction(ESceneImportStage::GeneratingLODs, LevelBase, Level, MaxLevels, Msg);
        }

        const auto SimpStart = std::chrono::steady_clock::now();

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
        std::atomic<uint32> CompletedGroups{ 0u };
        FTaskGraph::Get().ParallelFor(GroupCount, [&](uint32 GIdx)
        {
            if (Progress && Progress->IsCancelled()) return;

            const TArray<uint32>& G = Groups[GIdx];
            FGroupResult& Res = GroupResults[GIdx];
            Res.GroupID = NextGroupID + GIdx;

            TArray<uint32> MergedIndices;
            MergedIndices.reserve(G.size() * MaxMeshletTriangles * 3u);
            TArray<FVector> ChildCenters;
            ChildCenters.reserve(G.size());
            TArray<float> ChildRadii;
            ChildRadii.reserve(G.size());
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

            auto ReportProgress = [&]()
            {
                const uint32 Done = CompletedGroups.fetch_add(1u, std::memory_order_relaxed) + 1u;
                if (Progress && (Done == GroupCount || (Done & 31u) == 0u))
                {
                    const float Frac = LevelBase + LevelSpan * (static_cast<float>(Done) / static_cast<float>(std::max(1u, GroupCount)));
                    char Msg[128]{};
                    std::snprintf(Msg, sizeof(Msg), "并行简化多级 Cluster DAG (LOD %u: %u/%u 组)...", Level, Done, GroupCount);
                    Progress->UpdateStageFraction(ESceneImportStage::GeneratingLODs, Frac, Level, MaxLevels, Msg);
                }
            };

            if (MergedIndices.size() < 3u)
            {
                ReportProgress();
                return;
            }

            // Build compact local dense vertex buffer (drops 4x zero-weight Tangent floats & isolates group working set to L2 cache)
            FCompactVertexTable CompactTable;
            CompactTable.Reset(MergedIndices.size());
            TArray<FLocalSimplifyVertex> LocalVerts;
            TArray<uint32> LocalToGlobal;
            TArray<uint32> LocalIndices(MergedIndices.size());
            LocalVerts.reserve(std::min<size_t>(MergedIndices.size(), 2048u));
            LocalToGlobal.reserve(std::min<size_t>(MergedIndices.size(), 2048u));

            FVector MinP(1e30f, 1e30f, 1e30f);
            FVector MaxP(-1e30f, -1e30f, -1e30f);
            for (size_t i = 0; i < MergedIndices.size(); ++i)
            {
                const uint32 GlobalIdx = MergedIndices[i];
                if (GlobalIdx >= TotalLOD0Verts)
                {
                    ReportProgress();
                    return;
                }
                bool bInserted = false;
                const uint32 LocalIdx = CompactTable.FindOrAdd(GlobalIdx, static_cast<uint32>(LocalToGlobal.size()), bInserted);
                if (bInserted)
                {
                    const FStaticMeshVertex& SrcV = LOD0.Vertices[GlobalIdx];
                    FLocalSimplifyVertex DstV{};
                    DstV.Position[0] = SrcV.Position[0];
                    DstV.Position[1] = SrcV.Position[1];
                    DstV.Position[2] = SrcV.Position[2];
                    DstV.Attributes[0] = SrcV.Normal[0];
                    DstV.Attributes[1] = SrcV.Normal[1];
                    DstV.Attributes[2] = SrcV.Normal[2];
                    DstV.Attributes[3] = SrcV.UV[0];
                    DstV.Attributes[4] = SrcV.UV[1];
                    LocalVerts.push_back(DstV);
                    LocalToGlobal.push_back(GlobalIdx);

                    MinP.X = std::min(MinP.X, SrcV.Position[0]);
                    MinP.Y = std::min(MinP.Y, SrcV.Position[1]);
                    MinP.Z = std::min(MinP.Z, SrcV.Position[2]);
                    MaxP.X = std::max(MaxP.X, SrcV.Position[0]);
                    MaxP.Y = std::max(MaxP.Y, SrcV.Position[1]);
                    MaxP.Z = std::max(MaxP.Z, SrcV.Position[2]);
                }
                LocalIndices[i] = LocalIdx;
            }
            if (LocalVerts.empty())
            {
                ReportProgress();
                return;
            }

            const float GroupExtent = std::max({ MaxP.X - MinP.X, MaxP.Y - MinP.Y, MaxP.Z - MinP.Z });
            const size_t TargetCount = std::max<size_t>(3u, LocalIndices.size() / 2u);

            TArray<uint32> SimplifiedLocal(LocalIndices.size());
            float SimplifyErr = 0.0f;
            // Quadric simplification weighted by compact Normal[3] + UV[2] (5 contiguous floats)
            const float AttrWeights[5] = { 0.45f, 0.45f, 0.45f, 0.85f, 0.85f };
            size_t ActualIdx = meshopt_simplifyWithAttributes(
                SimplifiedLocal.data(),
                LocalIndices.data(),
                LocalIndices.size(),
                &LocalVerts[0].Position[0],
                LocalVerts.size(),
                sizeof(FLocalSimplifyVertex),
                &LocalVerts[0].Attributes[0],
                sizeof(FLocalSimplifyVertex),
                AttrWeights,
                5,
                nullptr,
                TargetCount,
                0.05f,
                meshopt_SimplifyLockBorder,
                &SimplifyErr);
            SimplifiedLocal.resize(ActualIdx);
            if (SimplifiedLocal.size() < 3u)
            {
                SimplifiedLocal = LocalIndices;
            }
            if (!std::isfinite(SimplifyErr)) SimplifyErr = 0.0f;
            const float WorldErr = SimplifyErr * std::max(GroupExtent, 1e-4f);
            Res.GroupError = std::max(MaxChildErr + 1e-4f, MaxChildErr + WorldErr);

            const size_t MaxML = meshopt_buildMeshletsBound(SimplifiedLocal.size(), MaxMeshletVertices, MaxMeshletTriangles);
            TArray<meshopt_Meshlet> RawML(MaxML);
            TArray<uint32> MLVerts(MaxML * MaxMeshletVertices);
            TArray<uint8> MLTris(MaxML * MaxMeshletTriangles * 3u);
            const size_t MLCount = meshopt_buildMeshlets(
                RawML.data(), MLVerts.data(), MLTris.data(),
                SimplifiedLocal.data(), SimplifiedLocal.size(),
                &LocalVerts[0].Position[0], LocalVerts.size(), sizeof(FLocalSimplifyVertex),
                MaxMeshletVertices, MaxMeshletTriangles, 0.5f);
            RawML.resize(MLCount);

            // Only emit parent clusters if this group actually reduced cluster count
            if (MLCount == 0u || MLCount >= G.size())
            {
                ReportProgress();
                return;
            }
            for (size_t m = 0; m < MLCount; ++m)
            {
                const auto& RM = RawML[m];
                FMeshlet OutML{};
                std::memcpy(OutML.BoundsCenter, Res.GroupBoundsCenter, sizeof(OutML.BoundsCenter));
                OutML.BoundsRadius = Res.GroupBoundsRadius;
                OutML.ConeCutoff = 1.0f; // Conservative disable for merged LOD parents
                OutML.FirstDrawIndex = static_cast<uint32>(Res.NewDrawIndices.size());
                OutML.MaterialIndex = GroupMat;
                const meshopt_Bounds B = meshopt_computeMeshletBounds(
                    &MLVerts[RM.vertex_offset], &MLTris[RM.triangle_offset], RM.triangle_count,
                    &LocalVerts[0].Position[0], LocalVerts.size(), sizeof(FLocalSimplifyVertex));
                std::memcpy(OutML.BoundsCenter, B.center, sizeof(OutML.BoundsCenter));
                OutML.BoundsRadius = B.radius;
                OutML.VertexCount = RM.vertex_count;
                OutML.TriangleCount = RM.triangle_count;
                for (uint32 t = 0; t < RM.triangle_count * 3u; ++t)
                {
                    const uint8 LocalV = MLTris[RM.triangle_offset + t];
                    Res.NewDrawIndices.push_back(LocalToGlobal[MLVerts[RM.vertex_offset + LocalV]]);
                }
                Res.NewClusters.push_back(OutML);
            }

            ReportProgress();
        });

        SimplifyMsAcc += std::chrono::duration<double, std::milli>(std::chrono::steady_clock::now() - SimpStart).count();

        if (Progress && Progress->IsCancelled()) return;

        NextGroupID += GroupCount;
        TArray<uint32> NextLevelIndices;
        for (uint32 GIdx = 0; GIdx < GroupCount; ++GIdx)
        {
            const auto& Res = GroupResults[GIdx];
            if (Res.NewClusters.empty()) continue;

            // Stamp ParentLODError & ParentLODBounds onto children WITHOUT overwriting SelfLODBounds
            for (uint32 CIdx : Groups[GIdx])
            {
                FGPUClusterLODInfo& ChildInfo = DAG.ClusterLODInfos[CIdx];
                ChildInfo.ParentLODError = Res.GroupError;
                std::memcpy(ChildInfo.ParentLODBoundsCenter, Res.GroupBoundsCenter, sizeof(ChildInfo.ParentLODBoundsCenter));
                ChildInfo.ParentLODBoundsRadius = Res.GroupBoundsRadius;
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
                std::memcpy(ParentInfo.SelfLODBoundsCenter, Res.GroupBoundsCenter, sizeof(ParentInfo.SelfLODBoundsCenter));
                ParentInfo.SelfLODBoundsRadius = Res.GroupBoundsRadius;
                std::memcpy(ParentInfo.ParentLODBoundsCenter, Res.GroupBoundsCenter, sizeof(ParentInfo.ParentLODBoundsCenter));
                ParentInfo.ParentLODBoundsRadius = Res.GroupBoundsRadius;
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
    const auto BVHStart = std::chrono::steady_clock::now();
    const uint32 TotalClusters = static_cast<uint32>(DAG.Clusters.size());
    TArray<FGPUBVHNode> TempNodes;
    TArray<uint32> CurNodeLevel;
    for (uint32 i = 0; i < TotalClusters; i += 4u)
    {
        const uint32 Count = std::min(4u, TotalClusters - i);
        TArray<FVector> Centers;
        TArray<float> Radii;
        TArray<FVector> LODCenters;
        TArray<float> LODRadii;
        Centers.reserve(Count);
        Radii.reserve(Count);
        LODCenters.reserve(Count);
        LODRadii.reserve(Count);
        float MinErr = 1e30f;
        float MaxParentErr = 0.0f;
        for (uint32 k = 0; k < Count; ++k)
        {
            const FMeshlet& ML = DAG.Clusters[i + k];
            const FGPUClusterLODInfo& Info = DAG.ClusterLODInfos[i + k];
            Centers.emplace_back(ML.BoundsCenter[0], ML.BoundsCenter[1], ML.BoundsCenter[2]);
            Radii.push_back(ML.BoundsRadius);
            LODCenters.emplace_back(Info.SelfLODBoundsCenter[0], Info.SelfLODBoundsCenter[1], Info.SelfLODBoundsCenter[2]);
            LODRadii.push_back(Info.SelfLODBoundsRadius);
            LODCenters.emplace_back(Info.ParentLODBoundsCenter[0], Info.ParentLODBoundsCenter[1], Info.ParentLODBoundsCenter[2]);
            LODRadii.push_back(Info.ParentLODBoundsRadius);
            MinErr = std::min(MinErr, Info.LODError);
            MaxParentErr = std::max(MaxParentErr, Info.ParentLODError);
        }
        FGPUBVHNode Leaf{};
        ComputeMergedSphere(Centers, Radii, Leaf.BoundsCenter, Leaf.BoundsRadius);
        ComputeMergedSphere(LODCenters, LODRadii, Leaf.LODBoundsCenter, Leaf.LODBoundsRadius);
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
            TArray<FVector> LODCenters;
            TArray<float> LODRadii;
            Centers.reserve(Count);
            Radii.reserve(Count);
            LODCenters.reserve(Count);
            LODRadii.reserve(Count);
            float MinErr = 1e30f;
            float MaxParentErr = 0.0f;
            for (uint32 k = 0; k < Count; ++k)
            {
                const FGPUBVHNode& C = TempNodes[CurNodeLevel[i + k]];
                Centers.emplace_back(C.BoundsCenter[0], C.BoundsCenter[1], C.BoundsCenter[2]);
                Radii.push_back(C.BoundsRadius);
                LODCenters.emplace_back(C.LODBoundsCenter[0], C.LODBoundsCenter[1], C.LODBoundsCenter[2]);
                LODRadii.push_back(C.LODBoundsRadius);
                MinErr = std::min(MinErr, C.MinLODError);
                MaxParentErr = std::max(MaxParentErr, C.MaxParentLODError);
            }
            FGPUBVHNode Node{};
            ComputeMergedSphere(Centers, Radii, Node.BoundsCenter, Node.BoundsRadius);
            ComputeMergedSphere(LODCenters, LODRadii, Node.LODBoundsCenter, Node.LODBoundsRadius);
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

    const double BVHMs = std::chrono::duration<double, std::milli>(std::chrono::steady_clock::now() - BVHStart).count();
    const double TotalSec = std::chrono::duration<double>(std::chrono::steady_clock::now() - TotalStart).count();
    UNICORN_LOG(LogAssetCore, Display,
        "BuildClusterDAG 完成 (总耗时 %.2fs: 划分 %.2fs [meshopt_partitionClusters], 简化+重分簇 %.2fs, BVH %.2fs): Level0=%u -> 总计=%zu 簇 (MaxLOD=%u, BVH=%zu 节点)",
        TotalSec,
        PartitionMsAcc * 0.001,
        SimplifyMsAcc * 0.001,
        BVHMs * 0.001,
        DAG.Level0ClusterCount,
        DAG.Clusters.size(),
        DAG.MaxLODLevel,
        DAG.BVHNodes.size());
}
