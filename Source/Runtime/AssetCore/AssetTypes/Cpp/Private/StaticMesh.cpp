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

    // Load & deduplicate material albedo textures into Bindless SRV heap
    MaterialAlbedoTextures.clear();
    MaterialAlbedoTextures.resize(RenderData.Materials.size());
    TMap<FString, FRHITextureRef> TexCache;
    uint32 LoadedUniqueCount = 0;

    for (size_t i = 0; i < RenderData.Materials.size(); ++i)
    {
        const FString& TexPath = RenderData.Materials[i].AlbedoTexturePath;
        if (TexPath.empty())
        {
            continue;
        }
        auto It = TexCache.find(TexPath);
        if (It != TexCache.end())
        {
            MaterialAlbedoTextures[i] = It->second;
            continue;
        }
        TSharedPtr<UTexture2D> Img = FTextureImporter::LoadTextureRGBA8(TexPath, /*bSRGB=*/true);
        if (!Img || Img->PixelsRGBA8.empty())
        {
            continue;
        }
        FRHITextureDesc TDesc;
        TDesc.Width = Img->Width;
        TDesc.Height = Img->Height;
        TDesc.Depth = 1;
        TDesc.MipLevels = 1;
        TDesc.Format = EPixelFormat::R8G8B8A8_SRGB;
        TDesc.Usage = ETextureUsageFlags::Sampled;
        TDesc.DebugName = std::filesystem::path(TexPath).filename().string();

        FRHITextureRef GpuTex = RHI.CreateTexture2D(TDesc, Img->PixelsRGBA8.data(), Img->PixelsRGBA8.size());
        TexCache.emplace(TexPath, GpuTex);
        MaterialAlbedoTextures[i] = GpuTex;
        ++LoadedUniqueCount;
    }

    if (LoadedUniqueCount > 0)
    {
        UNICORN_LOG(LogAssetCore, Display, "模型 [%s] 已上传 %u 张唯一 Albedo 贴图至 Bindless 堆（共 %zu 个材质）",
            Name.c_str(), LoadedUniqueCount, RenderData.Materials.size());
    }
}
