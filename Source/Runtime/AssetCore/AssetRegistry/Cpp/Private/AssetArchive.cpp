#include "AssetArchive.h"
#include "Misc/Paths.h"

namespace
{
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
        char Buffer[16384];
        while (In.read(Buffer, sizeof(Buffer)) || In.gcount() > 0)
        {
            InOutHash = HashFNV1a64(Buffer, static_cast<size_t>(In.gcount()), InOutHash);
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
    void WriteArray(std::ofstream& Out, const TArray<T>& Arr)
    {
        const uint32 Count = static_cast<uint32>(Arr.size());
        WritePOD(Out, Count);
        if (Count > 0) Out.write(reinterpret_cast<const char*>(Arr.data()), sizeof(T) * Count);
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
}

uint64 FAssetArchive::ComputeSourceModelHash(const FString& SourceModelPath)
{
    uint64 Hash = 14695981039346656037ull;
    const std::filesystem::path P(SourceModelPath);
    if (!HashFileStream64(P, Hash))
    {
        return 0;
    }

    // If source is .obj or .gltf, include sibling .mtl / .bin with matching stem when present
    FString Ext = P.extension().string();
    std::transform(Ext.begin(), Ext.end(), Ext.begin(), [](unsigned char C) { return static_cast<char>(std::tolower(C)); });
    if (Ext == ".obj" || Ext == ".gltf")
    {
        std::filesystem::path SidecarPath = P;
        SidecarPath.replace_extension(Ext == ".obj" ? ".mtl" : ".bin");
        if (std::filesystem::exists(SidecarPath))
        {
            const char Sep = '|';
            Hash = HashFNV1a64(&Sep, 1, Hash);
            HashFileStream64(SidecarPath, Hash);
        }
    }
    return Hash;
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

bool FAssetArchive::SaveStaticMesh(const UStaticMesh& Mesh, const FString& FilePath, uint64 SourceHash, uint64 OptionsHash)
{
    const std::filesystem::path P(FilePath);
    if (P.has_parent_path())
    {
        std::filesystem::create_directories(P.parent_path());
    }

    std::ofstream Out(P, std::ios::binary | std::ios::trunc);
    if (!Out.is_open())
    {
        UNICORN_LOG(LogAssetCore, Error, "无法写入模型 .uasset 缓存: %s", FilePath.c_str());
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
        WriteString(Out, M.MetallicRoughnessTexturePath);
        WriteString(Out, M.EmissiveTexturePath);
        const uint8 AlphaMaskByte = M.bAlphaMasked ? 1u : 0u;
        WritePOD(Out, AlphaMaskByte);
        WritePOD(Out, M.AlphaCutoff);
    }

    // LODs (including per-model Meshlet cluster buffers)
    const uint32 LodCount = static_cast<uint32>(Mesh.RenderData.LODs.size());
    WritePOD(Out, LodCount);
    for (const auto& L : Mesh.RenderData.LODs)
    {
        WriteArray(Out, L.Vertices);
        WriteArray(Out, L.Indices);
        WriteArray(Out, L.Sections);
        WriteArray(Out, L.Meshlets);
        WriteArray(Out, L.MeshletVertices);
        WriteArray(Out, L.MeshletTriangles);
        WriteArray(Out, L.MeshletDrawIndices);
    }

    UNICORN_LOG(LogAssetCore, Display, "已保存分模型 .uasset 缓存: %s (Hash=%016llx, Meshlets=%zu)",
        FilePath.c_str(),
        static_cast<unsigned long long>(SourceHash),
        LodCount > 0 ? Mesh.RenderData.LODs[0].Meshlets.size() : 0);
    return Out.good();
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
        if (!ReadString(In, M.Name) || !ReadPOD(In, M.BaseColor) || !ReadPOD(In, M.Metallic) ||
            !ReadPOD(In, M.Roughness) || !ReadPOD(In, M.EmissiveColor) ||
            !ReadString(In, M.AlbedoTexturePath) ||
            !ReadString(In, M.MetallicRoughnessTexturePath) ||
            !ReadString(In, M.EmissiveTexturePath) ||
            !ReadPOD(In, AlphaMaskByte) || !ReadPOD(In, M.AlphaCutoff))
        {
            return nullptr;
        }
        M.bAlphaMasked = (AlphaMaskByte != 0u);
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

    UNICORN_LOG(LogAssetCore, Display, "命中分模型 .uasset 缓存: %s (LOD=%u, 顶点=%zu, Meshlets=%zu, 展开索引=%zu)",
        FilePath.c_str(), LodCount,
        LodCount > 0 ? Mesh->RenderData.LODs[0].Vertices.size() : 0,
        LodCount > 0 ? Mesh->RenderData.LODs[0].Meshlets.size() : 0,
        LodCount > 0 ? Mesh->RenderData.LODs[0].MeshletDrawIndices.size() : 0);
    return Mesh;
}

TSharedPtr<UStaticMesh> FAssetArchive::LoadOrCookStaticMesh(
    const FString& SourceModelPath,
    const FAssetImportOptions& Options,
    const FString& CacheDirOverride)
{
    if (Options.Progress)
    {
        Options.Progress->SetStage(
            ESceneImportStage::ImportingGeometry,
            0.12f,
            std::filesystem::path(SourceModelPath).filename().string(),
            0,
            1);
        if (Options.Progress->IsCancelled())
        {
            return nullptr;
        }
    }

    const uint64 SourceHash = ComputeSourceModelHash(SourceModelPath);
    const uint64 OptionsHash = ComputeImportOptionsHash(Options);
    const FString CachePath = GetModelCachePath(SourceModelPath, CacheDirOverride);

    if (SourceHash != 0)
    {
        if (TSharedPtr<UStaticMesh> Cached = LoadStaticMesh(CachePath, SourceHash, OptionsHash))
        {
            if (Options.Progress)
            {
                Options.Progress->SetStage(
                    ESceneImportStage::ProcessingMeshlets,
                    0.65f,
                    Cached->Name + " (.uasset)",
                    1,
                    1);
            }
            return Cached;
        }
    }

    FAssimpImporter Importer;
    TSharedPtr<UStaticMesh> Imported = Importer.ImportStaticMesh(SourceModelPath, Options);
    if (Options.Progress && Options.Progress->IsCancelled())
    {
        return nullptr;
    }
    if (Imported && Imported->IsValid() && SourceHash != 0)
    {
        SaveStaticMesh(*Imported, CachePath, SourceHash, OptionsHash);
    }
    return Imported;
}
