#include "StaticMesh.h"
#include "AssetImporter.h"
#include "DynamicRHI.h"

void UStaticMesh::UploadToGPU(FDynamicRHI& RHI)
{
    if (!IsValid())
    {
        return;
    }

    const auto& LOD0 = RenderData.LODs[0];
    VertexBuffer = RHI.CreateBuffer(
        { LOD0.Vertices.size() * sizeof(FStaticMeshVertex), sizeof(FStaticMeshVertex),
          EBufferUsageFlags::VertexBuffer | EBufferUsageFlags::StorageBuffer | EBufferUsageFlags::ShaderDeviceAddress,
          Name + "_VB" },
        LOD0.Vertices.data());

    IndexBuffer = RHI.CreateBuffer(
        { LOD0.Indices.size() * sizeof(uint32), sizeof(uint32),
          EBufferUsageFlags::IndexBuffer | EBufferUsageFlags::StorageBuffer | EBufferUsageFlags::ShaderDeviceAddress,
          Name + "_IB" },
        LOD0.Indices.data());

    // Load & deduplicate material textures (Albedo sRGB + MetallicRoughness linear) into Bindless SRV heap
    MaterialAlbedoTextures.clear();
    MaterialAlbedoTextures.resize(RenderData.Materials.size());
    MaterialMetallicRoughnessTextures.clear();
    MaterialMetallicRoughnessTextures.resize(RenderData.Materials.size());
    MaterialEmissiveTextures.clear();
    MaterialEmissiveTextures.resize(RenderData.Materials.size());

    TMap<FString, FRHITextureRef> TexCache;
    auto LoadOrGet = [&](const FString& TexPath, bool bSRGB, uint32& OutCounter) -> FRHITextureRef
    {
        if (TexPath.empty())
        {
            return nullptr;
        }
        const FString Key = (bSRGB ? "S:" : "L:") + TexPath;
        auto It = TexCache.find(Key);
        if (It != TexCache.end())
        {
            return It->second;
        }
        TSharedPtr<UTexture2D> Img = FTextureImporter::LoadTextureRGBA8(TexPath, bSRGB);
        if (!Img || Img->PixelsRGBA8.empty())
        {
            return nullptr;
        }
        FRHITextureDesc TDesc;
        TDesc.Width = Img->Width;
        TDesc.Height = Img->Height;
        TDesc.Depth = 1;
        TDesc.MipLevels = 1u + static_cast<uint32>(std::floor(std::log2(static_cast<double>(std::max(Img->Width, Img->Height)))));
        TDesc.Format = bSRGB ? EPixelFormat::R8G8B8A8_SRGB : EPixelFormat::R8G8B8A8_UNORM;
        TDesc.Usage = ETextureUsageFlags::Sampled;
        TDesc.DebugName = std::filesystem::path(TexPath).filename().string();

        FRHITextureRef GpuTex = RHI.CreateTexture2D(TDesc, Img->PixelsRGBA8.data(), Img->PixelsRGBA8.size());
        TexCache.emplace(Key, GpuTex);
        ++OutCounter;
        return GpuTex;
    };

    uint32 LoadedAlbedoCount = 0;
    uint32 LoadedMRCount = 0;
    uint32 LoadedEmissiveCount = 0;
    for (size_t i = 0; i < RenderData.Materials.size(); ++i)
    {
        MaterialAlbedoTextures[i] = LoadOrGet(RenderData.Materials[i].AlbedoTexturePath, /*bSRGB=*/true, LoadedAlbedoCount);
        MaterialMetallicRoughnessTextures[i] = LoadOrGet(RenderData.Materials[i].MetallicRoughnessTexturePath, /*bSRGB=*/false, LoadedMRCount);
        MaterialEmissiveTextures[i] = LoadOrGet(RenderData.Materials[i].EmissiveTexturePath, /*bSRGB=*/true, LoadedEmissiveCount);
    }

    if (LoadedAlbedoCount > 0 || LoadedMRCount > 0 || LoadedEmissiveCount > 0)
    {
        UNICORN_LOG(LogAssetCore, Display, "模型 [%s] 已上传 %u 张 Albedo + %u 张 MetallicRoughness + %u 张 Emissive 贴图至 Bindless 堆（共 %zu 个材质）",
            Name.c_str(), LoadedAlbedoCount, LoadedMRCount, LoadedEmissiveCount, RenderData.Materials.size());
    }
}
