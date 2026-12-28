#include "StaticMesh.h"
#include "AssetImporter.h"
#include "DynamicRHI.h"
#include "HAL/TaskGraph.h"

void UStaticMesh::DecodeTexturesCPU(FSceneImportProgress* Progress)
{
    PredecodedTextures.clear();
    if (!IsValid() || RenderData.Materials.empty())
    {
        return;
    }

    struct FTexDecodeJob
    {
        FString Key;
        FString Path;
        bool bSRGB = true;
    };

    TArray<FTexDecodeJob> Jobs;
    TMap<FString, uint32> Seen;
    auto EnqueueIfUnique = [&](const FString& TexPath, bool bSRGB)
    {
        if (TexPath.empty()) return;
        const FString Key = (bSRGB ? "S:" : "L:") + TexPath;
        if (Seen.find(Key) == Seen.end())
        {
            Seen.emplace(Key, static_cast<uint32>(Jobs.size()));
            Jobs.push_back({ Key, TexPath, bSRGB });
        }
    };

    for (const auto& Mat : RenderData.Materials)
    {
        EnqueueIfUnique(Mat.AlbedoTexturePath, true);
        EnqueueIfUnique(Mat.MetallicRoughnessTexturePath, false);
        EnqueueIfUnique(Mat.EmissiveTexturePath, true);
    }

    const uint32 TotalJobs = static_cast<uint32>(Jobs.size());
    if (TotalJobs == 0)
    {
        if (Progress)
        {
            Progress->SetStage(ESceneImportStage::DecodingTextures, 0.85f, "", 0, 0);
        }
        return;
    }

    if (Progress)
    {
        Progress->SetStage(ESceneImportStage::DecodingTextures, 0.65f, "", 0, TotalJobs);
    }

    TArray<TSharedPtr<UTexture2D>> Decoded(TotalJobs);
    std::atomic<uint32> Completed{ 0 };

    FTaskGraph::Get().ParallelFor(TotalJobs, [&](uint32 Idx)
    {
        if (Progress && Progress->IsCancelled())
        {
            return;
        }
        const auto& Job = Jobs[Idx];
        Decoded[Idx] = FTextureImporter::LoadTextureRGBA8(Job.Path, Job.bSRGB);

        const uint32 Done = Completed.fetch_add(1, std::memory_order_relaxed) + 1;
        if (Progress)
        {
            const float P = 0.65f + 0.20f * (static_cast<float>(Done) / static_cast<float>(TotalJobs));
            Progress->UpdateProgress(P, Done, TotalJobs, std::filesystem::path(Job.Path).filename().string());
        }
    });

    if (Progress && Progress->IsCancelled())
    {
        PredecodedTextures.clear();
        return;
    }

    for (uint32 i = 0; i < TotalJobs; ++i)
    {
        if (Decoded[i])
        {
            PredecodedTextures.emplace(Jobs[i].Key, std::move(Decoded[i]));
        }
    }
}

void UStaticMesh::UploadToGPU(FDynamicRHI& RHI, FSceneImportProgress* Progress)
{
    if (!IsValid())
    {
        return;
    }

    if (Progress)
    {
        Progress->SetStage(ESceneImportStage::UploadingToGPU, 0.86f, Name + " (Mesh)", 0, 1);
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
        TSharedPtr<UTexture2D> Img;
        auto PreIt = PredecodedTextures.find(Key);
        if (PreIt != PredecodedTextures.end())
        {
            Img = PreIt->second;
        }
        else
        {
            Img = FTextureImporter::LoadTextureRGBA8(TexPath, bSRGB);
        }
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
    const uint32 TotalMats = static_cast<uint32>(RenderData.Materials.size());
    for (size_t i = 0; i < RenderData.Materials.size(); ++i)
    {
        MaterialAlbedoTextures[i] = LoadOrGet(RenderData.Materials[i].AlbedoTexturePath, /*bSRGB=*/true, LoadedAlbedoCount);
        MaterialMetallicRoughnessTextures[i] = LoadOrGet(RenderData.Materials[i].MetallicRoughnessTexturePath, /*bSRGB=*/false, LoadedMRCount);
        MaterialEmissiveTextures[i] = LoadOrGet(RenderData.Materials[i].EmissiveTexturePath, /*bSRGB=*/true, LoadedEmissiveCount);
        if (Progress && TotalMats > 0)
        {
            const uint32 Done = static_cast<uint32>(i + 1);
            const float P = 0.86f + 0.10f * (static_cast<float>(Done) / static_cast<float>(TotalMats));
            Progress->UpdateProgress(P, Done, TotalMats, RenderData.Materials[i].Name);
        }
    }

    PredecodedTextures.clear();

    if (LoadedAlbedoCount > 0 || LoadedMRCount > 0 || LoadedEmissiveCount > 0)
    {
        UNICORN_LOG(LogAssetCore, Display, "模型 [%s] 已上传 %u 张 Albedo + %u 张 MetallicRoughness + %u 张 Emissive 贴图至 Bindless 堆（共 %zu 个材质）",
            Name.c_str(), LoadedAlbedoCount, LoadedMRCount, LoadedEmissiveCount, RenderData.Materials.size());
    }
}
