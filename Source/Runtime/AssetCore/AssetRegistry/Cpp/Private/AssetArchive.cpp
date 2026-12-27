#include "AssetArchive.h"
#include "AssetImporter.h"

namespace
{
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

bool FAssetArchive::SaveStaticMesh(const UStaticMesh& Mesh, const FString& FilePath)
{
    const std::filesystem::path P(FilePath);
    if (P.has_parent_path())
    {
        std::filesystem::create_directories(P.parent_path());
    }

    std::ofstream Out(P, std::ios::binary);
    if (!Out.is_open())
    {
        UNICORN_LOG(LogAssetCore, Error, "无法写入 .uasset 缓存: %s", FilePath.c_str());
        return false;
    }

    WritePOD(Out, Magic);
    WritePOD(Out, Version);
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
        WriteString(Out, M.AlbedoTexturePath);
    }

    // LODs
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
    }

    UNICORN_LOG(LogAssetCore, Display, "已保存 .uasset 二进制缓存: %s", FilePath.c_str());
    return Out.good();
}

TSharedPtr<UStaticMesh> FAssetArchive::LoadStaticMesh(const FString& FilePath)
{
    std::ifstream In(FilePath, std::ios::binary);
    if (!In.is_open())
    {
        return nullptr;
    }

    uint32 FileMagic = 0, FileVer = 0;
    if (!ReadPOD(In, FileMagic) || !ReadPOD(In, FileVer) || FileMagic != Magic || FileVer != Version)
    {
        UNICORN_LOG(LogAssetCore, Warning, ".uasset 魔数或版本不匹配: %s", FilePath.c_str());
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
        if (!ReadString(In, M.Name) || !ReadPOD(In, M.BaseColor) || !ReadPOD(In, M.Metallic) ||
            !ReadPOD(In, M.Roughness) || !ReadString(In, M.AlbedoTexturePath))
        {
            return nullptr;
        }
    }

    uint32 LodCount = 0;
    if (!ReadPOD(In, LodCount)) return nullptr;
    Mesh->RenderData.LODs.resize(LodCount);
    for (uint32 i = 0; i < LodCount; ++i)
    {
        auto& L = Mesh->RenderData.LODs[i];
        if (!ReadArray(In, L.Vertices) || !ReadArray(In, L.Indices) || !ReadArray(In, L.Sections) ||
            !ReadArray(In, L.Meshlets) || !ReadArray(In, L.MeshletVertices) || !ReadArray(In, L.MeshletTriangles))
        {
            return nullptr;
        }
    }

    UNICORN_LOG(LogAssetCore, Display, "已加载 .uasset 缓存: %s (LOD=%u, 顶点=%zu, Meshlets=%zu)",
        FilePath.c_str(), LodCount,
        LodCount > 0 ? Mesh->RenderData.LODs[0].Vertices.size() : 0,
        LodCount > 0 ? Mesh->RenderData.LODs[0].Meshlets.size() : 0);
    return Mesh;
}
