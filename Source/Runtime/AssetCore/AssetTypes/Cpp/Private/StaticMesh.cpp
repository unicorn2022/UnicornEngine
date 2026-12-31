#include "StaticMesh.h"
#include "AssetImporter.h"
#include "DynamicRHI.h"
#include "HAL/TaskGraph.h"

#include <chrono>

namespace
{
    FString MakeAlbedoKey(const FMaterialAssetData& Mat)
    {
        if (Mat.AlbedoTexturePath.empty() && Mat.OpacityTexturePath.empty())
        {
            return {};
        }
        return "S:" + Mat.AlbedoTexturePath +
            (Mat.OpacityTexturePath.empty() ? "" : ("|A:" + Mat.OpacityTexturePath));
    }

    TSharedPtr<UTexture2D> LoadAlbedoWithOptionalOpacity(const FString& AlbedoPath, const FString& OpacityPath)
    {
        TSharedPtr<UTexture2D> Albedo;
        if (!AlbedoPath.empty())
        {
            Albedo = FTextureImporter::LoadTextureRGBA8(AlbedoPath, true);
        }

        if (!OpacityPath.empty() && OpacityPath != AlbedoPath)
        {
            TSharedPtr<UTexture2D> Mask = FTextureImporter::LoadTextureRGBA8(OpacityPath, false);
            if (Mask && Mask->Width > 0 && Mask->Height > 0)
            {
                if (!Albedo || Albedo->Width == 0 || Albedo->Height == 0)
                {
                    Albedo = std::make_shared<UTexture2D>();
                    Albedo->Width = Mask->Width;
                    Albedo->Height = Mask->Height;
                    Albedo->bSRGB = true;
                    Albedo->PixelsRGBA8.assign(static_cast<size_t>(Mask->Width) * Mask->Height * 4u, 255u);
                }

                const uint32 AW = Albedo->Width;
                const uint32 AH = Albedo->Height;
                const uint32 MW = Mask->Width;
                const uint32 MH = Mask->Height;
                const bool bUseMaskAlpha = Mask->bHasAlphaTransparency;

                for (uint32 y = 0; y < AH; ++y)
                {
                    const uint32 my = std::min(MH - 1u, (y * MH) / AH);
                    for (uint32 x = 0; x < AW; ++x)
                    {
                        const uint32 mx = std::min(MW - 1u, (x * MW) / AW);
                        const size_t MaskOff = (static_cast<size_t>(my) * MW + mx) * 4u;
                        const uint8 AlphaVal = bUseMaskAlpha
                            ? Mask->PixelsRGBA8[MaskOff + 3u]
                            : Mask->PixelsRGBA8[MaskOff + 0u];
                        Albedo->PixelsRGBA8[(static_cast<size_t>(y) * AW + x) * 4u + 3u] = AlphaVal;
                    }
                }
                Albedo->bHasAlphaTransparency = true;
            }
        }
        return Albedo;
    }
}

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
        FString OpacityPath;
        bool bSRGB = true;
        bool bIsAlbedo = false;
    };

    TArray<FTexDecodeJob> Jobs;
    TMap<FString, uint32> Seen;
    auto EnqueueIfUnique = [&](const FString& Key, const FString& TexPath, const FString& OpacityPath, bool bSRGB, bool bIsAlbedo)
    {
        if (Key.empty()) return;
        if (Seen.find(Key) == Seen.end())
        {
            Seen.emplace(Key, static_cast<uint32>(Jobs.size()));
            Jobs.push_back({ Key, TexPath, OpacityPath, bSRGB, bIsAlbedo });
        }
    };

    for (const auto& Mat : RenderData.Materials)
    {
        const FString AlbedoKey = MakeAlbedoKey(Mat);
        EnqueueIfUnique(AlbedoKey, Mat.AlbedoTexturePath, Mat.OpacityTexturePath, true, true);
        if (!Mat.MetallicRoughnessTexturePath.empty())
        {
            EnqueueIfUnique("L:" + Mat.MetallicRoughnessTexturePath, Mat.MetallicRoughnessTexturePath, "", false, false);
        }
        if (!Mat.NormalTexturePath.empty())
        {
            EnqueueIfUnique("L:" + Mat.NormalTexturePath, Mat.NormalTexturePath, "", false, false);
        }
        if (!Mat.EmissiveTexturePath.empty())
        {
            EnqueueIfUnique("S:" + Mat.EmissiveTexturePath, Mat.EmissiveTexturePath, "", true, false);
        }
        if (!Mat.ThicknessTexturePath.empty())
        {
            EnqueueIfUnique("L:" + Mat.ThicknessTexturePath, Mat.ThicknessTexturePath, "", false, false);
        }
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
        TSharedPtr<UTexture2D> Img = Job.bIsAlbedo
            ? LoadAlbedoWithOptionalOpacity(Job.Path, Job.OpacityPath)
            : FTextureImporter::LoadTextureRGBA8(Job.Path, Job.bSRGB);
        if (Img && !Img->PixelsRGBA8.empty())
        {
            Succeeded.fetch_add(1, std::memory_order_relaxed);
            TotalRgbaBytes.fetch_add(Img->PixelsRGBA8.size(), std::memory_order_relaxed);
        }
        Decoded[Idx] = std::move(Img);

        const uint32 Done = Completed.fetch_add(1, std::memory_order_relaxed) + 1;
        if (Progress)
        {
            const FString LabelPath = Job.Path.empty() ? Job.OpacityPath : Job.Path;
            Progress->UpdateStage(
                ESceneImportStage::DecodingTextures,
                Done,
                TotalJobs,
                std::filesystem::path(LabelPath).filename().string());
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

    // Auto-enable alpha cutout masking for any material whose Albedo texture carries real alpha transparency
    uint32 AutoMaskedCount = 0;
    for (auto& Mat : RenderData.Materials)
    {
        if (Mat.bAlphaMasked) continue;
        const FString Key = MakeAlbedoKey(Mat);
        if (Key.empty()) continue;
        auto It = PredecodedTextures.find(Key);
        if (It != PredecodedTextures.end() && It->second && It->second->bHasAlphaTransparency)
        {
            Mat.bAlphaMasked = true;
            Mat.bDoubleSided = true;
            Mat.AlphaCutoff = 0.5f;
            ++AutoMaskedCount;
        }
    }
    if (AutoMaskedCount > 0)
    {
        UNICORN_LOG(LogAssetCore, Display, "模型 [%s] 自动识别 %u 个带透明通道材质并启用 Alpha Mask (Cutoff=0.50)",
            Name.c_str(), AutoMaskedCount);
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
    MaterialNormalTextures.clear();
    MaterialNormalTextures.resize(RenderData.Materials.size());
    MaterialEmissiveTextures.clear();
    MaterialEmissiveTextures.resize(RenderData.Materials.size());
    MaterialThicknessTextures.clear();
    MaterialThicknessTextures.resize(RenderData.Materials.size());

    // Build deduplicated texture upload queue
    TMap<FString, bool> Seen;
    auto Enqueue = [&](const FString& Key, const FString& TexPath, const FString& OpacityPath, bool bSRGB, bool bIsAlbedo)
    {
        if (Key.empty()) return;
        if (Seen.find(Key) == Seen.end())
        {
            Seen.emplace(Key, true);
            GPUUploadState.UniqueJobs.push_back({ Key, TexPath, OpacityPath, bSRGB, bIsAlbedo });
        }
    };
    for (const auto& Mat : RenderData.Materials)
    {
        Enqueue(MakeAlbedoKey(Mat), Mat.AlbedoTexturePath, Mat.OpacityTexturePath, true, true);
        if (!Mat.MetallicRoughnessTexturePath.empty())
        {
            Enqueue("L:" + Mat.MetallicRoughnessTexturePath, Mat.MetallicRoughnessTexturePath, "", false, false);
        }
        if (!Mat.NormalTexturePath.empty())
        {
            Enqueue("L:" + Mat.NormalTexturePath, Mat.NormalTexturePath, "", false, false);
        }
        if (!Mat.EmissiveTexturePath.empty())
        {
            Enqueue("S:" + Mat.EmissiveTexturePath, Mat.EmissiveTexturePath, "", true, false);
        }
        if (!Mat.ThicknessTexturePath.empty())
        {
            Enqueue("L:" + Mat.ThicknessTexturePath, Mat.ThicknessTexturePath, "", false, false);
        }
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
            Img = Job.bIsAlbedo
                ? LoadAlbedoWithOptionalOpacity(Job.Path, Job.OpacityPath)
                : FTextureImporter::LoadTextureRGBA8(Job.Path, Job.bSRGB);
        }

        if (Img && !Img->PixelsRGBA8.empty())
        {
            const FString LabelPath = Job.Path.empty() ? Job.OpacityPath : Job.Path;
            FRHITextureDesc TDesc;
            TDesc.Width = Img->Width;
            TDesc.Height = Img->Height;
            TDesc.Depth = 1;
            TDesc.MipLevels = 1u + static_cast<uint32>(std::floor(std::log2(static_cast<double>(std::max(Img->Width, Img->Height)))));
            TDesc.Format = Job.bSRGB ? EPixelFormat::R8G8B8A8_SRGB : EPixelFormat::R8G8B8A8_UNORM;
            TDesc.Usage = ETextureUsageFlags::Sampled;
            TDesc.DebugName = std::filesystem::path(LabelPath).filename().string();

            FRHITextureRef GpuTex = RHI.CreateTexture2D(TDesc, Img->PixelsRGBA8.data(), Img->PixelsRGBA8.size());
            GPUUploadState.TexCache.emplace(Job.Key, GpuTex);

            if (Job.bIsAlbedo && Img->bHasAlphaTransparency)
            {
                for (auto& Mat : RenderData.Materials)
                {
                    if (!Mat.bAlphaMasked && MakeAlbedoKey(Mat) == Job.Key)
                    {
                        Mat.bAlphaMasked = true;
                        Mat.bDoubleSided = true;
                        Mat.AlphaCutoff = 0.5f;
                    }
                }
            }
        }

        if (Progress)
        {
            const FString LabelPath = Job.Path.empty() ? Job.OpacityPath : Job.Path;
            Progress->UpdateStage(
                ESceneImportStage::UploadingToGPU,
                1u + static_cast<uint64>(GPUUploadState.NextJobIdx),
                TotalSteps,
                std::filesystem::path(LabelPath).filename().string());
        }

        const double ElapsedMs = std::chrono::duration<double, std::milli>(
            std::chrono::steady_clock::now() - StartTime).count();
        if (ElapsedMs >= BudgetMs)
        {
            return false;
        }
    }

    // Bind uploaded textures to materials
    TMap<FString, bool> CountedAlbedo, CountedMR, CountedNormal, CountedEmissive;
    auto BindByKey = [&](const FString& Key, TMap<FString, bool>& Counted, uint32& Counter) -> FRHITextureRef
    {
        if (Key.empty()) return nullptr;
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
        const auto& Mat = RenderData.Materials[i];
        MaterialAlbedoTextures[i] = BindByKey(MakeAlbedoKey(Mat), CountedAlbedo, GPUUploadState.LoadedAlbedo);
        MaterialMetallicRoughnessTextures[i] = BindByKey(
            Mat.MetallicRoughnessTexturePath.empty() ? "" : ("L:" + Mat.MetallicRoughnessTexturePath),
            CountedMR, GPUUploadState.LoadedMR);
        MaterialNormalTextures[i] = BindByKey(
            Mat.NormalTexturePath.empty() ? "" : ("L:" + Mat.NormalTexturePath),
            CountedNormal, GPUUploadState.LoadedNormal);
        MaterialEmissiveTextures[i] = BindByKey(
            Mat.EmissiveTexturePath.empty() ? "" : ("S:" + Mat.EmissiveTexturePath),
            CountedEmissive, GPUUploadState.LoadedEmissive);
        uint32 DummyThick = 0;
        TMap<FString, bool> CountedThick;
        MaterialThicknessTextures[i] = BindByKey(
            Mat.ThicknessTexturePath.empty() ? "" : ("L:" + Mat.ThicknessTexturePath),
            CountedThick, DummyThick);
    }

    const uint32 ACount = GPUUploadState.LoadedAlbedo;
    const uint32 MCount = GPUUploadState.LoadedMR;
    const uint32 NCount = GPUUploadState.LoadedNormal;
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

    if (ACount > 0 || MCount > 0 || NCount > 0 || ECount > 0)
    {
        UNICORN_LOG(LogAssetCore, Display, "模型 [%s] 已上传 %u 张 Albedo + %u 张 MetallicRoughness + %u 张 Normal + %u 张 Emissive 贴图至 Bindless 堆（共 %zu 个材质）",
            Name.c_str(), ACount, MCount, NCount, ECount, RenderData.Materials.size());
    }
    return true;
}

void UStaticMesh::UploadToGPU(FDynamicRHI& RHI, FSceneImportProgress* Progress)
{
    BeginGPUUpload(RHI, Progress);
    while (!StepGPUUpload(RHI, 1e9, Progress)) {}
}
