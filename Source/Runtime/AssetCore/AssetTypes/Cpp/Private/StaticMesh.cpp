#include "StaticMesh.h"
#include "AssetImporter.h"
#include "DynamicRHI.h"
#include "HAL/TaskGraph.h"

#include <chrono>

void UStaticMesh::DecodeTexturesCPU(FSceneImportProgress* Progress)
{
    PredecodedTextures.clear();
    if (!IsValid() || RenderData.Materials.empty())
    {
        if (Progress)
        {
            Progress->SkipStage(ESceneImportStage::DecodingTextures, "无材质贴图");
        }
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
            Progress->SkipStage(ESceneImportStage::DecodingTextures, "无贴图需解码");
        }
        return;
    }

    if (Progress)
    {
        Progress->BeginStage(ESceneImportStage::DecodingTextures, TotalJobs, "张", "并行解码材质贴图...");
    }

    TArray<TSharedPtr<UTexture2D>> Decoded(TotalJobs);
    std::atomic<uint32> Completed{ 0 };
    std::atomic<uint32> Succeeded{ 0 };
    std::atomic<uint64> TotalRgbaBytes{ 0 };

    FTaskGraph::Get().ParallelFor(TotalJobs, [&](uint32 Idx)
    {
        if (Progress && Progress->IsCancelled())
        {
            return;
        }
        const auto& Job = Jobs[Idx];
        TSharedPtr<UTexture2D> Img = FTextureImporter::LoadTextureRGBA8(Job.Path, Job.bSRGB);
        if (Img && !Img->PixelsRGBA8.empty())
        {
            Succeeded.fetch_add(1, std::memory_order_relaxed);
            TotalRgbaBytes.fetch_add(Img->PixelsRGBA8.size(), std::memory_order_relaxed);
        }
        Decoded[Idx] = std::move(Img);

        const uint32 Done = Completed.fetch_add(1, std::memory_order_relaxed) + 1;
        if (Progress)
        {
            Progress->UpdateStage(
                ESceneImportStage::DecodingTextures,
                Done,
                TotalJobs,
                std::filesystem::path(Job.Path).filename().string());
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

    if (Progress)
    {
        char Summary[96]{};
        std::snprintf(Summary, sizeof(Summary), "%u/%u 张 · %.1f MB RGBA",
            Succeeded.load(std::memory_order_relaxed),
            TotalJobs,
            static_cast<double>(TotalRgbaBytes.load(std::memory_order_relaxed)) / (1024.0 * 1024.0));
        Progress->CompleteStage(ESceneImportStage::DecodingTextures, Summary);
    }
}

void UStaticMesh::BeginGPUUpload(FDynamicRHI& RHI, FSceneImportProgress* Progress)
{
    GPUUploadState = {};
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

    MaterialAlbedoTextures.clear();
    MaterialAlbedoTextures.resize(RenderData.Materials.size());
    MaterialMetallicRoughnessTextures.clear();
    MaterialMetallicRoughnessTextures.resize(RenderData.Materials.size());
    MaterialEmissiveTextures.clear();
    MaterialEmissiveTextures.resize(RenderData.Materials.size());

    // Build deduplicated texture upload queue
    TMap<FString, bool> Seen;
    auto Enqueue = [&](const FString& TexPath, bool bSRGB)
    {
        if (TexPath.empty()) return;
        const FString Key = (bSRGB ? "S:" : "L:") + TexPath;
        if (Seen.find(Key) == Seen.end())
        {
            Seen.emplace(Key, true);
            GPUUploadState.UniqueJobs.push_back({ Key, TexPath, bSRGB });
        }
    };
    for (const auto& Mat : RenderData.Materials)
    {
        Enqueue(Mat.AlbedoTexturePath, true);
        Enqueue(Mat.MetallicRoughnessTexturePath, false);
        Enqueue(Mat.EmissiveTexturePath, true);
    }

    GPUUploadState.bActive = true;
    if (Progress)
    {
        const uint64 TotalSteps = 1u + static_cast<uint64>(GPUUploadState.UniqueJobs.size());
        Progress->BeginStage(ESceneImportStage::UploadingToGPU, TotalSteps, "项", Name + " (VB/IB 已上传)");
        Progress->UpdateStage(ESceneImportStage::UploadingToGPU, 1u, TotalSteps, Name + " (VB/IB)");
    }
}

bool UStaticMesh::StepGPUUpload(FDynamicRHI& RHI, double BudgetMs, FSceneImportProgress* Progress)
{
    if (!GPUUploadState.bActive)
    {
        return true;
    }

    const auto StartTime = std::chrono::steady_clock::now();
    const size_t TotalJobs = GPUUploadState.UniqueJobs.size();
    const uint64 TotalSteps = 1u + static_cast<uint64>(TotalJobs);

    while (GPUUploadState.NextJobIdx < TotalJobs)
    {
        const auto& Job = GPUUploadState.UniqueJobs[GPUUploadState.NextJobIdx++];
        TSharedPtr<UTexture2D> Img;
        auto PreIt = PredecodedTextures.find(Job.Key);
        if (PreIt != PredecodedTextures.end())
        {
            Img = PreIt->second;
            PredecodedTextures.erase(PreIt);
        }
        else
        {
            Img = FTextureImporter::LoadTextureRGBA8(Job.Path, Job.bSRGB);
        }

        if (Img && !Img->PixelsRGBA8.empty())
        {
            FRHITextureDesc TDesc;
            TDesc.Width = Img->Width;
            TDesc.Height = Img->Height;
            TDesc.Depth = 1;
            TDesc.MipLevels = 1u + static_cast<uint32>(std::floor(std::log2(static_cast<double>(std::max(Img->Width, Img->Height)))));
            TDesc.Format = Job.bSRGB ? EPixelFormat::R8G8B8A8_SRGB : EPixelFormat::R8G8B8A8_UNORM;
            TDesc.Usage = ETextureUsageFlags::Sampled;
            TDesc.DebugName = std::filesystem::path(Job.Path).filename().string();

            FRHITextureRef GpuTex = RHI.CreateTexture2D(TDesc, Img->PixelsRGBA8.data(), Img->PixelsRGBA8.size());
            GPUUploadState.TexCache.emplace(Job.Key, GpuTex);
        }

        if (Progress)
        {
            Progress->UpdateStage(
                ESceneImportStage::UploadingToGPU,
                1u + static_cast<uint64>(GPUUploadState.NextJobIdx),
                TotalSteps,
                std::filesystem::path(Job.Path).filename().string());
        }

        const double ElapsedMs = std::chrono::duration<double, std::milli>(
            std::chrono::steady_clock::now() - StartTime).count();
        if (ElapsedMs >= BudgetMs)
        {
            return false;
        }
    }

    // Bind uploaded textures to materials
    TMap<FString, bool> CountedAlbedo, CountedMR, CountedEmissive;
    auto BindTex = [&](const FString& TexPath, bool bSRGB, TMap<FString, bool>& Counted, uint32& Counter) -> FRHITextureRef
    {
        if (TexPath.empty()) return nullptr;
        const FString Key = (bSRGB ? "S:" : "L:") + TexPath;
        auto It = GPUUploadState.TexCache.find(Key);
        if (It == GPUUploadState.TexCache.end()) return nullptr;
        if (Counted.find(Key) == Counted.end())
        {
            Counted.emplace(Key, true);
            ++Counter;
        }
        return It->second;
    };

    for (size_t i = 0; i < RenderData.Materials.size(); ++i)
    {
        MaterialAlbedoTextures[i] = BindTex(RenderData.Materials[i].AlbedoTexturePath, true, CountedAlbedo, GPUUploadState.LoadedAlbedo);
        MaterialMetallicRoughnessTextures[i] = BindTex(RenderData.Materials[i].MetallicRoughnessTexturePath, false, CountedMR, GPUUploadState.LoadedMR);
        MaterialEmissiveTextures[i] = BindTex(RenderData.Materials[i].EmissiveTexturePath, true, CountedEmissive, GPUUploadState.LoadedEmissive);
    }

    const uint32 ACount = GPUUploadState.LoadedAlbedo;
    const uint32 MCount = GPUUploadState.LoadedMR;
    const uint32 ECount = GPUUploadState.LoadedEmissive;
    const uint32 UniqueUploaded = static_cast<uint32>(GPUUploadState.TexCache.size());

    PredecodedTextures.clear();
    GPUUploadState = {};

    if (Progress)
    {
        char Summary[96]{};
        std::snprintf(Summary, sizeof(Summary), "VB/IB + %u 张贴图", UniqueUploaded);
        Progress->CompleteStage(ESceneImportStage::UploadingToGPU, Summary);
    }

    if (ACount > 0 || MCount > 0 || ECount > 0)
    {
        UNICORN_LOG(LogAssetCore, Display, "模型 [%s] 已上传 %u 张 Albedo + %u 张 MetallicRoughness + %u 张 Emissive 贴图至 Bindless 堆（共 %zu 个材质）",
            Name.c_str(), ACount, MCount, ECount, RenderData.Materials.size());
    }
    return true;
}

void UStaticMesh::UploadToGPU(FDynamicRHI& RHI, FSceneImportProgress* Progress)
{
    BeginGPUUpload(RHI, Progress);
    while (!StepGPUUpload(RHI, 1e9, Progress)) {}
}
