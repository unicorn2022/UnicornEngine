#include "AssetArchive.h"
#include "LZ4ClusterPageCodec.h"
#include "HAL/TaskGraph.h"
#include "Misc/Paths.h"

namespace
{
    constexpr uint64 HashChunkSize = 4ull * 1024ull * 1024ull; // 4 MB parallel chunks
    constexpr size_t SaveChunkBytes = 4u * 1024u * 1024u;     // 4 MB write chunks

    FString FormatMB(uint64 Bytes)
    {
        char Buf[32]{};
        std::snprintf(Buf, sizeof(Buf), "%.1f MB", static_cast<double>(Bytes) / (1024.0 * 1024.0));
        return FString(Buf);
    }

    uint64 HashFNV1a64(const void* Data, size_t Size, uint64 Seed = 14695981039346656037ull)
    {
        const uint8* Bytes = static_cast<const uint8*>(Data);
        uint64 H = Seed;
        for (size_t i = 0; i < Size; ++i)
        {
            H ^= static_cast<uint64>(Bytes[i]);
            H *= 1099511628211ull;
        }
        return H;
    }

    bool HashFileStream64(const std::filesystem::path& Path, uint64& InOutHash)
    {
        std::ifstream In(Path, std::ios::binary);
        if (!In.is_open())
        {
            return false;
        }
        TArray<char> Buffer(HashChunkSize);
        while (In.read(Buffer.data(), static_cast<std::streamsize>(Buffer.size())) || In.gcount() > 0)
        {
            InOutHash = HashFNV1a64(Buffer.data(), static_cast<size_t>(In.gcount()), InOutHash);
        }
        return true;
    }

    FString NormalizePathKey(const FString& PathStr)
    {
        std::error_code Ec;
        std::filesystem::path P(PathStr);
        std::filesystem::path Norm = std::filesystem::weakly_canonical(P, Ec);
        FString S = (Ec ? P : Norm).generic_string();
        std::transform(S.begin(), S.end(), S.begin(), [](unsigned char C) { return static_cast<char>(std::tolower(C)); });
        return S;
    }

    template<typename T>
    void WritePOD(std::ofstream& Out, const T& Val)
    {
        Out.write(reinterpret_cast<const char*>(&Val), sizeof(T));
    }

    template<typename T>
    bool ReadPOD(std::ifstream& In, T& Val)
    {
        return static_cast<bool>(In.read(reinterpret_cast<char*>(&Val), sizeof(T)));
    }

    void WriteString(std::ofstream& Out, const FString& Str)
    {
        const uint32 Len = static_cast<uint32>(Str.size());
        WritePOD(Out, Len);
        if (Len > 0) Out.write(Str.data(), Len);
    }

    bool ReadString(std::ifstream& In, FString& Str)
    {
        uint32 Len = 0;
        if (!ReadPOD(In, Len)) return false;
        Str.resize(Len);
        if (Len > 0 && !In.read(Str.data(), Len)) return false;
        return true;
    }

    template<typename T>
    bool WriteArrayChunked(
        std::ofstream& Out,
        const TArray<T>& Arr,
        uint64& InOutWrittenBytes,
        uint64 TotalBytes,
        FSceneImportProgress* Progress)
    {
        const uint32 Count = static_cast<uint32>(Arr.size());
        WritePOD(Out, Count);
        InOutWrittenBytes += sizeof(Count);
        if (Count == 0) return true;

        const char* Ptr = reinterpret_cast<const char*>(Arr.data());
        size_t Remaining = sizeof(T) * static_cast<size_t>(Count);
        while (Remaining > 0)
        {
            if (Progress && Progress->IsCancelled())
            {
                return false;
            }
            const size_t Step = std::min(Remaining, SaveChunkBytes);
            Out.write(Ptr, static_cast<std::streamsize>(Step));
            if (!Out.good()) return false;
            Ptr += Step;
            Remaining -= Step;
            InOutWrittenBytes += static_cast<uint64>(Step);
            if (Progress)
            {
                const uint64 DoneMB = InOutWrittenBytes / (1024ull * 1024ull);
                const uint64 TotalMB = std::max<uint64>(1u, TotalBytes / (1024ull * 1024ull));
                Progress->UpdateStage(
                    ESceneImportStage::SavingCache,
                    std::min(DoneMB, TotalMB),
                    TotalMB,
                    FormatMB(InOutWrittenBytes) + " / " + FormatMB(TotalBytes));
            }
        }
        return true;
    }

    template<typename T>
    bool ReadArray(std::ifstream& In, TArray<T>& Arr)
    {
        uint32 Count = 0;
        if (!ReadPOD(In, Count)) return false;
        Arr.resize(Count);
        if (Count > 0 && !In.read(reinterpret_cast<char*>(Arr.data()), sizeof(T) * Count)) return false;
        return true;
    }

    uint64 EstimateMeshArchiveBytes(const UStaticMesh& Mesh)
    {
        uint64 Total = 256;
        for (const auto& M : Mesh.RenderData.Materials)
        {
            Total += 128 + M.Name.size() + M.AlbedoTexturePath.size() + M.OpacityTexturePath.size() +
                M.MetallicRoughnessTexturePath.size() + M.EmissiveTexturePath.size();
        }
        for (const auto& L : Mesh.RenderData.LODs)
        {
            Total += sizeof(uint32) * 7;
            Total += L.Vertices.size() * sizeof(FStaticMeshVertex);
            Total += L.Indices.size() * sizeof(uint32);
            Total += L.Sections.size() * sizeof(FStaticMeshSection);
            Total += L.Meshlets.size() * sizeof(FMeshlet);
            Total += L.MeshletVertices.size() * sizeof(uint32);
            Total += L.MeshletTriangles.size() * sizeof(uint8);
            Total += L.MeshletDrawIndices.size() * sizeof(uint32);
        }
        return Total;
    }
}

uint64 FAssetArchive::ComputeSourceModelHash(const FString& SourceModelPath, FSceneImportProgress* Progress)
{
    const std::filesystem::path P(SourceModelPath);
    std::error_code Ec;
    const uint64 PrimarySize = std::filesystem::file_size(P, Ec);
    if (Ec)
    {
        return 0;
    }

    // Optional sibling .mtl / .bin sidecar
    FString Ext = P.extension().string();
    std::transform(Ext.begin(), Ext.end(), Ext.begin(), [](unsigned char C) { return static_cast<char>(std::tolower(C)); });
    std::filesystem::path SidecarPath;
    uint64 SidecarSize = 0;
    if (Ext == ".obj" || Ext == ".gltf")
    {
        std::filesystem::path Cand = P;
        Cand.replace_extension(Ext == ".obj" ? ".mtl" : ".bin");
        if (std::filesystem::exists(Cand, Ec) && !Ec)
        {
            SidecarPath = Cand;
            SidecarSize = std::filesystem::file_size(Cand, Ec);
            if (Ec) SidecarSize = 0;
        }
    }

    const uint64 TotalBytes = PrimarySize + SidecarSize;
    const uint64 TotalMB = std::max<uint64>(1u, (TotalBytes + (1024ull * 1024ull - 1)) / (1024ull * 1024ull));

    uint64 CombinedHash = 14695981039346656037ull;
    if (PrimarySize > HashChunkSize)
    {
        const uint32 NumChunks = static_cast<uint32>((PrimarySize + HashChunkSize - 1) / HashChunkSize);
        TArray<uint64> ChunkHashes(NumChunks, 0);
        std::atomic<uint64> BytesHashed{ 0 };
        std::atomic<bool> bAnyReadError{ false };

        FTaskGraph::Get().ParallelFor(NumChunks, [&](uint32 ChunkIdx)
        {
            if (Progress && Progress->IsCancelled()) return;
            const uint64 Offset = static_cast<uint64>(ChunkIdx) * HashChunkSize;
            const uint64 Len = std::min<uint64>(HashChunkSize, PrimarySize - Offset);

            std::ifstream In(P, std::ios::binary);
            if (!In.is_open())
            {
                bAnyReadError.store(true, std::memory_order_release);
                return;
            }
            In.seekg(static_cast<std::streamoff>(Offset), std::ios::beg);
            TArray<char> Buf(static_cast<size_t>(Len));
            if (!In.read(Buf.data(), static_cast<std::streamsize>(Len)))
            {
                bAnyReadError.store(true, std::memory_order_release);
                return;
            }

            ChunkHashes[ChunkIdx] = HashFNV1a64(Buf.data(), static_cast<size_t>(Len));

            const uint64 DoneBytes = BytesHashed.fetch_add(Len, std::memory_order_relaxed) + Len;
            if (Progress)
            {
                const uint64 DoneMB = std::min<uint64>(TotalMB, static_cast<uint64>(DoneBytes) / (1024ull * 1024ull));
                Progress->UpdateStage(
                    ESceneImportStage::HashingAndCache,
                    DoneMB,
                    TotalMB,
                    "全量哈希校验 " + FormatMB(DoneBytes) + " / " + FormatMB(TotalBytes));
            }
        });

        if ((Progress && Progress->IsCancelled()) || bAnyReadError.load(std::memory_order_acquire))
        {
            return 0;
        }

        // Deterministically fold chunk hashes in chunk index order
        CombinedHash = HashFNV1a64(&PrimarySize, sizeof(PrimarySize), CombinedHash);
        CombinedHash = HashFNV1a64(ChunkHashes.data(), ChunkHashes.size() * sizeof(uint64), CombinedHash);
    }
    else
    {
        if (!HashFileStream64(P, CombinedHash))
        {
            return 0;
        }
        if (Progress)
        {
            Progress->UpdateStage(ESceneImportStage::HashingAndCache, TotalMB, TotalMB, "哈希校验 " + FormatMB(TotalBytes));
        }
    }

    if (!SidecarPath.empty())
    {
        const char Sep = '|';
        CombinedHash = HashFNV1a64(&Sep, 1, CombinedHash);
        HashFileStream64(SidecarPath, CombinedHash);
    }

    return CombinedHash;
}

uint64 FAssetArchive::ComputeImportOptionsHash(const FAssetImportOptions& Options)
{
    uint64 Hash = 14695981039346656037ull;
    const uint32 Ver = Version;
    const uint8 Flags[3] = {
        Options.bGenerateLODs ? 1u : 0u,
        Options.bBuildMeshlets ? 1u : 0u,
        Options.bConvertToUECoords ? 1u : 0u
    };
    Hash = HashFNV1a64(&Ver, sizeof(Ver), Hash);
    Hash = HashFNV1a64(Flags, sizeof(Flags), Hash);
    Hash = HashFNV1a64(&Options.UniformScale, sizeof(Options.UniformScale), Hash);
    return Hash;
}

FString FAssetArchive::GetModelCachePath(const FString& SourceModelPath, const FString& CacheDirOverride)
{
    const FString NormKey = NormalizePathKey(SourceModelPath);
    const uint64 PathHash = HashFNV1a64(NormKey.data(), NormKey.size());
    FString Stem = std::filesystem::path(SourceModelPath).stem().string();
    for (char& C : Stem)
    {
        if (!std::isalnum(static_cast<unsigned char>(C)) && C != '_' && C != '-') C = '_';
    }
    char Hex[17]{};
    std::snprintf(Hex, sizeof(Hex), "%016llx", static_cast<unsigned long long>(PathHash));
    const FString BaseDir = CacheDirOverride.empty() ? FPaths::AssetCacheDir() : CacheDirOverride;
    return BaseDir + "/" + Stem + "_" + Hex + ".uasset";
}

bool FAssetArchive::SaveStaticMesh(
    const UStaticMesh& Mesh,
    const FString& FilePath,
    uint64 SourceHash,
    uint64 OptionsHash,
    FSceneImportProgress* Progress)
{
    const std::filesystem::path P(FilePath);
    if (P.has_parent_path())
    {
        std::filesystem::create_directories(P.parent_path());
    }

    const uint64 TotalBytes = EstimateMeshArchiveBytes(Mesh);
    const uint64 TotalMB = std::max<uint64>(1u, (TotalBytes + (1024ull * 1024ull - 1)) / (1024ull * 1024ull));
    if (Progress)
    {
        Progress->BeginStage(ESceneImportStage::SavingCache, TotalMB, "MB", "写入 .uasset 缓存...");
    }

    std::ofstream Out(P, std::ios::binary | std::ios::trunc);
    if (!Out.is_open())
    {
        UNICORN_LOG(LogAssetCore, Error, "无法写入模型 .uasset 缓存: %s", FilePath.c_str());
        if (Progress) Progress->FailStage(ESceneImportStage::SavingCache, "无法打开缓存文件写入");
        return false;
    }

    WritePOD(Out, Magic);
    WritePOD(Out, Version);
    WritePOD(Out, SourceHash);
    WritePOD(Out, OptionsHash);
    WriteString(Out, Mesh.Name);
    WriteString(Out, Mesh.SourcePath);
    WritePOD(Out, Mesh.RenderData.LocalBounds);

    // Materials
    uint64 WrittenBytes = 1024;
    const uint32 MatCount = static_cast<uint32>(Mesh.RenderData.Materials.size());
    WritePOD(Out, MatCount);
    for (const auto& M : Mesh.RenderData.Materials)
    {
        WriteString(Out, M.Name);
        WritePOD(Out, M.BaseColor);
        WritePOD(Out, M.Metallic);
        WritePOD(Out, M.Roughness);
        WritePOD(Out, M.EmissiveColor);
        WriteString(Out, M.AlbedoTexturePath);
        WriteString(Out, M.OpacityTexturePath);
        WriteString(Out, M.MetallicRoughnessTexturePath);
        WriteString(Out, M.NormalTexturePath);
        WriteString(Out, M.EmissiveTexturePath);
        WriteString(Out, M.TransmissionTexturePath);
        WriteString(Out, M.ThicknessTexturePath);
        const uint8 AlphaMaskByte = (M.bAlphaMasked ? 1u : 0u) | (M.bDoubleSided ? 2u : 0u);
        WritePOD(Out, AlphaMaskByte);
        WritePOD(Out, M.AlphaCutoff);
        const uint8 ShadingByte = static_cast<uint8>(M.ShadingModel);
        const uint8 BlendByte = static_cast<uint8>(M.BlendMode);
        WritePOD(Out, ShadingByte);
        WritePOD(Out, BlendByte);
        WritePOD(Out, M.TransmissionFactor);
        WritePOD(Out, M.IOR);
        WritePOD(Out, M.ThicknessFactor);
        WritePOD(Out, M.AttenuationDistance);
        WritePOD(Out, M.AttenuationColor);
        WritePOD(Out, M.ClearCoatFactor);
        WritePOD(Out, M.ClearCoatRoughness);
    }

    // Skeleton & Animations (v8)
    const auto& Skel = Mesh.RenderData.Skeleton;
    const uint8 HasSkel = Skel.IsValid() ? 1u : 0u;
    WritePOD(Out, HasSkel);
    if (HasSkel)
    {
        WritePOD(Out, Skel.CoordConvertMatrix);
        WritePOD(Out, Skel.InvCoordConvertMatrix);
        const uint32 NodeCount = static_cast<uint32>(Skel.Nodes.size());
        WritePOD(Out, NodeCount);
        for (const auto& N : Skel.Nodes)
        {
            WriteString(Out, N.Name);
            WritePOD(Out, N.ParentIndex);
            WritePOD(Out, N.BoneIndex);
            WritePOD(Out, N.LocalBindMatrix);
        }
        const uint32 BoneCount = static_cast<uint32>(Skel.Bones.size());
        WritePOD(Out, BoneCount);
        for (const auto& B : Skel.Bones)
        {
            WriteString(Out, B.Name);
            WritePOD(Out, B.NodeIndex);
            WritePOD(Out, B.OffsetMatrix);
        }
        const uint32 ClipCount = static_cast<uint32>(Skel.Clips.size());
        WritePOD(Out, ClipCount);
        for (const auto& C : Skel.Clips)
        {
            WriteString(Out, C.Name);
            WritePOD(Out, C.DurationSeconds);
            WritePOD(Out, C.TicksPerSecond);
            const uint32 ChCount = static_cast<uint32>(C.Channels.size());
            WritePOD(Out, ChCount);
            for (const auto& Ch : C.Channels)
            {
                WritePOD(Out, Ch.NodeIndex);
                WriteArrayChunked(Out, Ch.PositionKeys, WrittenBytes, TotalBytes, nullptr);
                WriteArrayChunked(Out, Ch.RotationKeys, WrittenBytes, TotalBytes, nullptr);
                WriteArrayChunked(Out, Ch.ScaleKeys, WrittenBytes, TotalBytes, nullptr);
            }
        }
        WriteArrayChunked(Out, Skel.VertexInfluences, WrittenBytes, TotalBytes, nullptr);
        // MorphTargets & MorphTracks (v10)
        const uint32 MorphCount = static_cast<uint32>(Skel.MorphTargets.size());
        WritePOD(Out, MorphCount);
        for (const auto& MT : Skel.MorphTargets)
        {
            WriteString(Out, MT.Name);
            WriteArrayChunked(Out, MT.SparseDeltas, WrittenBytes, TotalBytes, nullptr);
        }
        const uint32 MorphTrackCount = static_cast<uint32>(Skel.MorphTracks.size());
        WritePOD(Out, MorphTrackCount);
        for (const auto& Tr : Skel.MorphTracks)
        {
            WritePOD(Out, Tr.TargetIndex);
            WriteArrayChunked(Out, Tr.Keys, WrittenBytes, TotalBytes, nullptr);
        }
    }

    const uint32 LodCount = static_cast<uint32>(Mesh.RenderData.LODs.size());
    WritePOD(Out, LodCount);
    for (const auto& L : Mesh.RenderData.LODs)
    {
        const bool bOk =
            WriteArrayChunked(Out, L.Vertices, WrittenBytes, TotalBytes, Progress) &&
            WriteArrayChunked(Out, L.Indices, WrittenBytes, TotalBytes, Progress) &&
            WriteArrayChunked(Out, L.Sections, WrittenBytes, TotalBytes, Progress) &&
            WriteArrayChunked(Out, L.Meshlets, WrittenBytes, TotalBytes, Progress) &&
            WriteArrayChunked(Out, L.MeshletVertices, WrittenBytes, TotalBytes, Progress) &&
            WriteArrayChunked(Out, L.MeshletTriangles, WrittenBytes, TotalBytes, Progress) &&
            WriteArrayChunked(Out, L.MeshletDrawIndices, WrittenBytes, TotalBytes, Progress);
        if (!bOk)
        {
            Out.close();
            std::error_code RmEc;
            std::filesystem::remove(P, RmEc);
            return false;
        }
    }

    // v13: Persist ClusterDAG + 128 KB LZ4 Compressed Virtual Cluster Page Tail Section & Offset Directory!
    const auto& DAG = Mesh.RenderData.ClusterDAG;
    const uint8 HasDAG = DAG.IsValid() ? 1u : 0u;
    WritePOD(Out, HasDAG);
    if (HasDAG)
    {
        WritePOD(Out, DAG.Level0ClusterCount);
        WritePOD(Out, DAG.MaxLODLevel);
        WriteArrayChunked(Out, DAG.Clusters, WrittenBytes, TotalBytes, nullptr);
        WriteArrayChunked(Out, DAG.ClusterLODInfos, WrittenBytes, TotalBytes, nullptr);
        WriteArrayChunked(Out, DAG.ClusterDrawIndices, WrittenBytes, TotalBytes, nullptr);
        WriteArrayChunked(Out, DAG.BVHNodes, WrittenBytes, TotalBytes, nullptr);
    }

    TArray<FNaniteCompressedPageMeta> PageDir;
    const TArray<FMeshlet>* PageClustersSrc = HasDAG ? &DAG.Clusters
        : (!Mesh.RenderData.LODs.empty() ? &Mesh.RenderData.LODs[0].Meshlets : nullptr);
    const TArray<uint32>* PageDrawIdxSrc = HasDAG ? &DAG.ClusterDrawIndices
        : (!Mesh.RenderData.LODs.empty() ? &Mesh.RenderData.LODs[0].MeshletDrawIndices : nullptr);
    const TArray<FStaticMeshVertex>* BaseVertsSrc = !Mesh.RenderData.LODs.empty()
        ? &Mesh.RenderData.LODs[0].Vertices : nullptr;

    if (PageClustersSrc && !PageClustersSrc->empty() && BaseVertsSrc && !BaseVertsSrc->empty())
    {
        TArray<uint8> RawScratch;
        RawScratch.reserve(VirtualPageSizeBytes);
        uint32 Cur = 0u;
        const uint32 End = static_cast<uint32>(PageClustersSrc->size());
        while (Cur < End)
        {
            RawScratch.clear();
            uint32 Cnt = 0u;
            bool bHasRoot = false;
            while ((Cur + Cnt) < End)
            {
                const uint32 Idx = Cur + Cnt;
                const FMeshlet& ML = (*PageClustersSrc)[Idx];
                const uint32 EstBytes = static_cast<uint32>(sizeof(FMeshlet) + sizeof(FGPUClusterLODInfo)) +
                                        std::min(ML.VertexCount, 256u) * static_cast<uint32>(sizeof(FStaticMeshVertex)) +
                                        ML.TriangleCount * 12u;
                if (Cnt > 0u && (RawScratch.size() + EstBytes) > VirtualPageSizeBytes)
                {
                    break;
                }
                const uint8* MPtr = reinterpret_cast<const uint8*>(&ML);
                RawScratch.insert(RawScratch.end(), MPtr, MPtr + sizeof(FMeshlet));
                if (HasDAG && Idx < DAG.ClusterLODInfos.size())
                {
                    const auto& LInfo = DAG.ClusterLODInfos[Idx];
                    const uint8* LPtr = reinterpret_cast<const uint8*>(&LInfo);
                    RawScratch.insert(RawScratch.end(), LPtr, LPtr + sizeof(FGPUClusterLODInfo));
                    if (LInfo.ParentLODError >= 1e20f) bHasRoot = true;
                }
                if (PageDrawIdxSrc && (ML.FirstDrawIndex + ML.TriangleCount * 3u) <= PageDrawIdxSrc->size())
                {
                    const uint32 TriIdxCnt = ML.TriangleCount * 3u;
                    for (uint32 k = 0; k < TriIdxCnt; ++k)
                    {
                        const uint32 VIdx = (*PageDrawIdxSrc)[ML.FirstDrawIndex + k];
                        if (VIdx < BaseVertsSrc->size() && (RawScratch.size() + sizeof(FStaticMeshVertex)) <= VirtualPageSizeBytes)
                        {
                            const uint8* VPtr = reinterpret_cast<const uint8*>(&(*BaseVertsSrc)[VIdx]);
                            RawScratch.insert(RawScratch.end(), VPtr, VPtr + sizeof(FStaticMeshVertex));
                        }
                    }
                }
                ++Cnt;
            }
            if (RawScratch.empty()) RawScratch.resize(64u, 0u);

            const bool bRootPinned = ((Cur + Cnt) == End) || bHasRoot;
            TArray<uint8> LZ4Bytes = FLZ4ClusterPageCodec::CompressBlock(RawScratch.data(), RawScratch.size());
            const uint64 PageFileOff = static_cast<uint64>(Out.tellp());
            if (!LZ4Bytes.empty())
            {
                Out.write(reinterpret_cast<const char*>(LZ4Bytes.data()), static_cast<std::streamsize>(LZ4Bytes.size()));
                WrittenBytes += LZ4Bytes.size();
            }

            FNaniteCompressedPageMeta Meta{};
            Meta.ClusterOffset     = Cur;
            Meta.ClusterCount      = Cnt;
            Meta.UncompressedBytes = static_cast<uint32>(RawScratch.size());
            Meta.CompressedBytes   = static_cast<uint32>(LZ4Bytes.size());
            Meta.FileByteOffset    = PageFileOff;
            Meta.bRootPinned       = bRootPinned ? 1u : 0u;
            PageDir.push_back(Meta);
            Cur += Cnt;
        }
    }

    // Write fixed-position footer directory at end of .uasset so LoadStaticMeshStreamingRootOnly can jump straight to it!
    const uint64 DirectoryFileOffset = static_cast<uint64>(Out.tellp());
    const uint32 PageDirCount = static_cast<uint32>(PageDir.size());
    WritePOD(Out, PageDirCount);
    if (PageDirCount > 0u)
    {
        Out.write(reinterpret_cast<const char*>(PageDir.data()), static_cast<std::streamsize>(PageDirCount * sizeof(FNaniteCompressedPageMeta)));
    }
    WritePOD(Out, DirectoryFileOffset);
    WritePOD(Out, PageTailMagic);

    Out.flush();
    const bool bGood = Out.good();
    Out.close();
    if (bGood && Progress)
    {
        Progress->CompleteStage(ESceneImportStage::SavingCache, P.filename().string() + " · " + FormatMB(WrittenBytes));
    }

    UNICORN_LOG(LogAssetCore, Display, "已保存分模型 .uasset 缓存: %s (Hash=%016llx, 体积=%s, Meshlets=%zu)",
        FilePath.c_str(),
        static_cast<unsigned long long>(SourceHash),
        FormatMB(WrittenBytes).c_str(),
        LodCount > 0 ? Mesh.RenderData.LODs[0].Meshlets.size() : 0);
    return bGood;
}

TSharedPtr<UStaticMesh> FAssetArchive::LoadStaticMesh(const FString& FilePath, uint64 ExpectedSourceHash, uint64 ExpectedOptionsHash)
{
    std::ifstream In(FilePath, std::ios::binary);
    if (!In.is_open())
    {
        return nullptr;
    }

    uint32 FileMagic = 0, FileVer = 0;
    uint64 FileSourceHash = 0, FileOptionsHash = 0;
    if (!ReadPOD(In, FileMagic) || !ReadPOD(In, FileVer) || FileMagic != Magic || FileVer != Version)
    {
        UNICORN_LOG(LogAssetCore, Warning, "模型 .uasset 魔数或版本不匹配，将重新展开: %s", FilePath.c_str());
        return nullptr;
    }
    if (!ReadPOD(In, FileSourceHash) || !ReadPOD(In, FileOptionsHash))
    {
        return nullptr;
    }
    if (ExpectedSourceHash != 0 && FileSourceHash != ExpectedSourceHash)
    {
        UNICORN_LOG(LogAssetCore, Display, "源模型内容已变更，自动失效缓存并重新展开: %s", FilePath.c_str());
        return nullptr;
    }
    if (ExpectedOptionsHash != 0 && FileOptionsHash != ExpectedOptionsHash)
    {
        UNICORN_LOG(LogAssetCore, Display, "导入参数已变更，自动失效缓存并重新展开: %s", FilePath.c_str());
        return nullptr;
    }

    auto Mesh = std::make_shared<UStaticMesh>();
    if (!ReadString(In, Mesh->Name) || !ReadString(In, Mesh->SourcePath) || !ReadPOD(In, Mesh->RenderData.LocalBounds))
    {
        return nullptr;
    }

    uint32 MatCount = 0;
    if (!ReadPOD(In, MatCount)) return nullptr;
    Mesh->RenderData.Materials.resize(MatCount);
    for (uint32 i = 0; i < MatCount; ++i)
    {
        auto& M = Mesh->RenderData.Materials[i];
        uint8 AlphaMaskByte = 0u;
        uint8 ShadingByte = 0u;
        uint8 BlendByte = 0u;
        if (!ReadString(In, M.Name) || !ReadPOD(In, M.BaseColor) || !ReadPOD(In, M.Metallic) ||
            !ReadPOD(In, M.Roughness) || !ReadPOD(In, M.EmissiveColor) ||
            !ReadString(In, M.AlbedoTexturePath) ||
            !ReadString(In, M.OpacityTexturePath) ||
            !ReadString(In, M.MetallicRoughnessTexturePath) ||
            !ReadString(In, M.NormalTexturePath) ||
            !ReadString(In, M.EmissiveTexturePath) ||
            !ReadString(In, M.TransmissionTexturePath) ||
            !ReadString(In, M.ThicknessTexturePath) ||
            !ReadPOD(In, AlphaMaskByte) || !ReadPOD(In, M.AlphaCutoff) ||
            !ReadPOD(In, ShadingByte) || !ReadPOD(In, BlendByte) ||
            !ReadPOD(In, M.TransmissionFactor) || !ReadPOD(In, M.IOR) ||
            !ReadPOD(In, M.ThicknessFactor) || !ReadPOD(In, M.AttenuationDistance) ||
            !ReadPOD(In, M.AttenuationColor) || !ReadPOD(In, M.ClearCoatFactor) ||
            !ReadPOD(In, M.ClearCoatRoughness))
        {
            return nullptr;
        }
        M.bAlphaMasked = (AlphaMaskByte & 1u) != 0u;
        M.bDoubleSided = (AlphaMaskByte & 2u) != 0u;
        M.ShadingModel = static_cast<EShadingModelID>(ShadingByte);
        M.BlendMode = static_cast<EMaterialBlendMode>(BlendByte);
    }

    uint8 HasSkel = 0u;
    if (!ReadPOD(In, HasSkel)) return nullptr;
    if (HasSkel)
    {
        auto& Skel = Mesh->RenderData.Skeleton;
        if (!ReadPOD(In, Skel.CoordConvertMatrix) || !ReadPOD(In, Skel.InvCoordConvertMatrix))
        {
            return nullptr;
        }
        uint32 NodeCount = 0;
        if (!ReadPOD(In, NodeCount)) return nullptr;
        Skel.Nodes.resize(NodeCount);
        for (uint32 i = 0; i < NodeCount; ++i)
        {
            auto& N = Skel.Nodes[i];
            if (!ReadString(In, N.Name) || !ReadPOD(In, N.ParentIndex) ||
                !ReadPOD(In, N.BoneIndex) || !ReadPOD(In, N.LocalBindMatrix))
            {
                return nullptr;
            }
        }
        uint32 BoneCount = 0;
        if (!ReadPOD(In, BoneCount)) return nullptr;
        Skel.Bones.resize(BoneCount);
        for (uint32 i = 0; i < BoneCount; ++i)
        {
            auto& B = Skel.Bones[i];
            if (!ReadString(In, B.Name) || !ReadPOD(In, B.NodeIndex) || !ReadPOD(In, B.OffsetMatrix))
            {
                return nullptr;
            }
        }
        uint32 ClipCount = 0;
        if (!ReadPOD(In, ClipCount)) return nullptr;
        Skel.Clips.resize(ClipCount);
        for (uint32 i = 0; i < ClipCount; ++i)
        {
            auto& C = Skel.Clips[i];
            uint32 ChCount = 0;
            if (!ReadString(In, C.Name) || !ReadPOD(In, C.DurationSeconds) ||
                !ReadPOD(In, C.TicksPerSecond) || !ReadPOD(In, ChCount))
            {
                return nullptr;
            }
            C.Channels.resize(ChCount);
            for (uint32 j = 0; j < ChCount; ++j)
            {
                auto& Ch = C.Channels[j];
                if (!ReadPOD(In, Ch.NodeIndex) ||
                    !ReadArray(In, Ch.PositionKeys) ||
                    !ReadArray(In, Ch.RotationKeys) ||
                    !ReadArray(In, Ch.ScaleKeys))
                {
                    return nullptr;
                }
            }
        }
        if (!ReadArray(In, Skel.VertexInfluences)) return nullptr;
        uint32 MorphCount = 0;
        if (!ReadPOD(In, MorphCount)) return nullptr;
        Skel.MorphTargets.resize(MorphCount);
        for (uint32 i = 0; i < MorphCount; ++i)
        {
            if (!ReadString(In, Skel.MorphTargets[i].Name) ||
                !ReadArray(In, Skel.MorphTargets[i].SparseDeltas))
            {
                return nullptr;
            }
        }
        uint32 MorphTrackCount = 0;
        if (!ReadPOD(In, MorphTrackCount)) return nullptr;
        Skel.MorphTracks.resize(MorphTrackCount);
        for (uint32 i = 0; i < MorphTrackCount; ++i)
        {
            if (!ReadPOD(In, Skel.MorphTracks[i].TargetIndex) ||
                !ReadArray(In, Skel.MorphTracks[i].Keys))
            {
                return nullptr;
            }
        }
    }

    uint32 LodCount = 0;
    if (!ReadPOD(In, LodCount)) return nullptr;
    Mesh->RenderData.LODs.resize(LodCount);
    for (uint32 i = 0; i < LodCount; ++i)
    {
        auto& L = Mesh->RenderData.LODs[i];
        if (!ReadArray(In, L.Vertices) || !ReadArray(In, L.Indices) || !ReadArray(In, L.Sections) ||
            !ReadArray(In, L.Meshlets) || !ReadArray(In, L.MeshletVertices) ||
            !ReadArray(In, L.MeshletTriangles) || !ReadArray(In, L.MeshletDrawIndices))
        {
            return nullptr;
        }
    }

    Mesh->CookedArchivePath = FilePath;
    uint8 HasDAG = 0u;
    if (ReadPOD(In, HasDAG))
    {
        if (HasDAG)
        {
            auto& DAG = Mesh->RenderData.ClusterDAG;
            if (!ReadPOD(In, DAG.Level0ClusterCount) ||
                !ReadPOD(In, DAG.MaxLODLevel) ||
                !ReadArray(In, DAG.Clusters) ||
                !ReadArray(In, DAG.ClusterLODInfos) ||
                !ReadArray(In, DAG.ClusterDrawIndices) ||
                !ReadArray(In, DAG.BVHNodes))
            {
                return nullptr;
            }
        }

        // Jump directly via fixed 12-byte tail footer (uint64 DirectoryFileOffset + uint32 PageTailMagic)
        In.seekg(-static_cast<std::streamoff>(sizeof(uint64) + sizeof(uint32)), std::ios::end);
        uint64 DirOff = 0ull;
        uint32 TailTag = 0u;
        if (ReadPOD(In, DirOff) && ReadPOD(In, TailTag) && TailTag == PageTailMagic)
        {
            In.seekg(static_cast<std::streamoff>(DirOff), std::ios::beg);
            uint32 DirCnt = 0u;
            if (ReadPOD(In, DirCnt) && DirCnt <= 1048576u)
            {
                Mesh->RenderData.ClusterDAG.VirtualPages.resize(DirCnt);
                if (DirCnt > 0u && !In.read(
                    reinterpret_cast<char*>(Mesh->RenderData.ClusterDAG.VirtualPages.data()),
                    static_cast<std::streamsize>(DirCnt * sizeof(FNaniteCompressedPageMeta))))
                {
                    Mesh->RenderData.ClusterDAG.VirtualPages.clear();
                }
            }
        }
    }

    UNICORN_LOG(LogAssetCore, Display, "命中分模型 .uasset 缓存: %s (LOD=%u, 顶点=%zu, Meshlets=%zu, LZ4虚拟页=%zu)",
        FilePath.c_str(), LodCount,
        LodCount > 0 ? Mesh->RenderData.LODs[0].Vertices.size() : 0,
        LodCount > 0 ? Mesh->RenderData.LODs[0].Meshlets.size() : 0,
        Mesh->RenderData.ClusterDAG.VirtualPages.size());
    return Mesh;
}

bool FAssetArchive::ReadCompressedPageSlice(
    const FString& FilePath,
    uint64 FileByteOffset,
    uint32 CompressedBytes,
    TArray<uint8>& OutCompressed)
{
    return FLZ4ClusterPageCodec::PReadFileSlice(FilePath, FileByteOffset, CompressedBytes, OutCompressed);
}

TSharedPtr<UStaticMesh> FAssetArchive::LoadStaticMeshStreamingRootOnly(
    const FString& FilePath,
    uint64 ExpectedSourceHash,
    uint64 ExpectedOptionsHash)
{
    std::ifstream In(FilePath, std::ios::binary);
    if (!In.is_open()) return nullptr;

    uint32 FileMagic = 0, FileVer = 0;
    uint64 FileSourceHash = 0, FileOptionsHash = 0;
    if (!ReadPOD(In, FileMagic) || !ReadPOD(In, FileVer) || FileMagic != Magic || FileVer != Version)
    {
        return nullptr;
    }
    if (!ReadPOD(In, FileSourceHash) || !ReadPOD(In, FileOptionsHash)) return nullptr;
    if (ExpectedSourceHash != 0 && FileSourceHash != ExpectedSourceHash) return nullptr;
    if (ExpectedOptionsHash != 0 && FileOptionsHash != ExpectedOptionsHash) return nullptr;

    auto Mesh = std::make_shared<UStaticMesh>();
    Mesh->CookedArchivePath = FilePath;
    if (!ReadString(In, Mesh->Name) || !ReadString(In, Mesh->SourcePath) || !ReadPOD(In, Mesh->RenderData.LocalBounds))
    {
        return nullptr;
    }

    uint32 MatCount = 0;
    if (!ReadPOD(In, MatCount)) return nullptr;
    Mesh->RenderData.Materials.resize(MatCount);
    for (uint32 i = 0; i < MatCount; ++i)
    {
        auto& M = Mesh->RenderData.Materials[i];
        uint8 AlphaMaskByte = 0u, ShadingByte = 0u, BlendByte = 0u;
        if (!ReadString(In, M.Name) || !ReadPOD(In, M.BaseColor) || !ReadPOD(In, M.Metallic) ||
            !ReadPOD(In, M.Roughness) || !ReadPOD(In, M.EmissiveColor) ||
            !ReadString(In, M.AlbedoTexturePath) || !ReadString(In, M.OpacityTexturePath) ||
            !ReadString(In, M.MetallicRoughnessTexturePath) || !ReadString(In, M.NormalTexturePath) ||
            !ReadString(In, M.EmissiveTexturePath) || !ReadString(In, M.TransmissionTexturePath) ||
            !ReadString(In, M.ThicknessTexturePath) || !ReadPOD(In, AlphaMaskByte) ||
            !ReadPOD(In, M.AlphaCutoff) || !ReadPOD(In, ShadingByte) || !ReadPOD(In, BlendByte) ||
            !ReadPOD(In, M.TransmissionFactor) || !ReadPOD(In, M.IOR) ||
            !ReadPOD(In, M.ThicknessFactor) || !ReadPOD(In, M.AttenuationDistance) ||
            !ReadPOD(In, M.AttenuationColor) || !ReadPOD(In, M.ClearCoatFactor) ||
            !ReadPOD(In, M.ClearCoatRoughness))
        {
            return nullptr;
        }
        M.bAlphaMasked = (AlphaMaskByte & 1u) != 0u;
        M.bDoubleSided = (AlphaMaskByte & 2u) != 0u;
        M.ShadingModel = static_cast<EShadingModelID>(ShadingByte);
        M.BlendMode    = static_cast<EMaterialBlendMode>(BlendByte);
    }

    // Jump straight to 12-byte footer at EOF -> read ONLY the 128 KB LZ4 page offset directory & pinned Root slices!
    In.seekg(-static_cast<std::streamoff>(sizeof(uint64) + sizeof(uint32)), std::ios::end);
    uint64 DirOff = 0ull;
    uint32 TailTag = 0u;
    if (!ReadPOD(In, DirOff) || !ReadPOD(In, TailTag) || TailTag != PageTailMagic)
    {
        return nullptr;
    }
    In.seekg(static_cast<std::streamoff>(DirOff), std::ios::beg);
    uint32 DirCnt = 0u;
    if (!ReadPOD(In, DirCnt) || DirCnt > 1048576u)
    {
        return nullptr;
    }
    auto& VPages = Mesh->RenderData.ClusterDAG.VirtualPages;
    VPages.resize(DirCnt);
    if (DirCnt > 0u && !In.read(
        reinterpret_cast<char*>(VPages.data()),
        static_cast<std::streamsize>(DirCnt * sizeof(FNaniteCompressedPageMeta))))
    {
        return nullptr;
    }
    return Mesh;
}

TSharedPtr<UStaticMesh> FAssetArchive::LoadOrCookStaticMesh(
    const FString& SourceModelPath,
    const FAssetImportOptions& Options,
    const FString& CacheDirOverride)
{
    const FString FileName = std::filesystem::path(SourceModelPath).filename().string();
    std::error_code SizeEc;
    const uint64 FileSize = std::filesystem::file_size(SourceModelPath, SizeEc);
    const uint64 TotalMB = SizeEc ? 1u : std::max<uint64>(1u, (FileSize + (1024ull * 1024ull - 1)) / (1024ull * 1024ull));

    if (Options.Progress)
    {
        if (!SizeEc)
        {
            Options.Progress->SetSourceInfo(FileName + " · " + FormatMB(FileSize));
        }
        Options.Progress->BeginStage(ESceneImportStage::HashingAndCache, TotalMB, "MB", FileName + " (全量并行哈希)");
        if (Options.Progress->IsCancelled())
        {
            return nullptr;
        }
    }

    const uint64 SourceHash = ComputeSourceModelHash(SourceModelPath, Options.Progress);
    if (Options.Progress && Options.Progress->IsCancelled())
    {
        return nullptr;
    }

    const uint64 OptionsHash = ComputeImportOptionsHash(Options);
    const FString CachePath = GetModelCachePath(SourceModelPath, CacheDirOverride);

    if (SourceHash != 0)
    {
        if (TSharedPtr<UStaticMesh> Cached = LoadStaticMesh(CachePath, SourceHash, OptionsHash))
        {
            if (Options.Progress)
            {
                std::error_code CacheEc;
                const uint64 CacheSize = std::filesystem::file_size(CachePath, CacheEc);
                Options.Progress->CompleteStage(
                    ESceneImportStage::HashingAndCache,
                    CacheEc ? "命中 .uasset 缓存" : ("命中缓存 · " + FormatMB(CacheSize)));
                Options.Progress->SkipStage(ESceneImportStage::ParsingGeometry, "缓存命中，已跳过");
                Options.Progress->SkipStage(ESceneImportStage::BuildingGeometry, "缓存命中，已跳过");
                Options.Progress->SkipStage(ESceneImportStage::OptimizingMeshlets, "缓存命中，已跳过");
                Options.Progress->SkipStage(ESceneImportStage::GeneratingLODs, "缓存命中，已跳过");
                Options.Progress->SkipStage(ESceneImportStage::SavingCache, "缓存命中，已跳过");
            }
            return Cached;
        }
    }

    if (Options.Progress)
    {
        Options.Progress->CompleteStage(ESceneImportStage::HashingAndCache, "未命中缓存，开始导入");
    }

    FAssimpImporter Importer;
    TSharedPtr<UStaticMesh> Imported = Importer.ImportStaticMesh(SourceModelPath, Options);
    if (Options.Progress && Options.Progress->IsCancelled())
    {
        return nullptr;
    }
    if (Imported && Imported->IsValid() && SourceHash != 0)
    {
        SaveStaticMesh(*Imported, CachePath, SourceHash, OptionsHash, Options.Progress);
    }
    else if (Options.Progress && Imported && Imported->IsValid())
    {
        Options.Progress->SkipStage(ESceneImportStage::SavingCache, "跳过缓存写入");
    }
    return Imported;
}
