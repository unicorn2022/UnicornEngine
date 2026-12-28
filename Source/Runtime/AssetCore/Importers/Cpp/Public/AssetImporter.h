#pragma once

#include "StaticMesh.h"
#include "Logging/LogMacros.h"

DECLARE_LOG_CATEGORY_EXTERN(LogAssetCore, Log);

enum class ESceneImportStage : uint8
{
    Idle = 0,
    ParsingScene,
    ImportingGeometry,
    ProcessingMeshlets,
    DecodingTextures,
    UploadingToGPU,
    Finalizing,
    Completed,
    Cancelled,
    Failed
};

// Thread-safe progress & cancellation state shared between coordinator/worker threads and editor UI
struct FSceneImportProgress
{
    std::atomic<uint8> Stage{ static_cast<uint8>(ESceneImportStage::Idle) };
    std::atomic<float> Progress01{ 0.0f };
    std::atomic<uint32> CompletedItems{ 0 };
    std::atomic<uint32> TotalItems{ 0 };
    std::atomic<bool> bCancelRequested{ false };

    mutable std::mutex TextMutex;
    FString TargetName;
    FString CurrentDetail;
    FString ErrorMessage;

    ESceneImportStage GetStage() const
    {
        return static_cast<ESceneImportStage>(Stage.load(std::memory_order_acquire));
    }

    bool IsCancelled() const
    {
        return bCancelRequested.load(std::memory_order_acquire);
    }

    void RequestCancel()
    {
        bCancelRequested.store(true, std::memory_order_release);
    }

    void SetStage(ESceneImportStage InStage, float InProgress01, const FString& InDetail = "", uint32 InCompleted = 0, uint32 InTotal = 0)
    {
        Stage.store(static_cast<uint8>(InStage), std::memory_order_release);
        Progress01.store(std::clamp(InProgress01, 0.0f, 1.0f), std::memory_order_release);
        CompletedItems.store(InCompleted, std::memory_order_release);
        TotalItems.store(InTotal, std::memory_order_release);
        if (!InDetail.empty())
        {
            SetDetail(InDetail);
        }
    }

    void UpdateProgress(float InProgress01, uint32 InCompleted, uint32 InTotal, const FString& InDetail = "")
    {
        Progress01.store(std::clamp(InProgress01, 0.0f, 1.0f), std::memory_order_release);
        CompletedItems.store(InCompleted, std::memory_order_release);
        TotalItems.store(InTotal, std::memory_order_release);
        if (!InDetail.empty())
        {
            SetDetail(InDetail);
        }
    }

    void SetTargetName(const FString& InTarget)
    {
        std::lock_guard<std::mutex> Lock(TextMutex);
        TargetName = InTarget;
    }

    void SetDetail(const FString& InDetail)
    {
        std::lock_guard<std::mutex> Lock(TextMutex);
        CurrentDetail = InDetail;
    }

    void SetError(const FString& InError)
    {
        std::lock_guard<std::mutex> Lock(TextMutex);
        ErrorMessage = InError;
    }

    void CopyTexts(FString& OutTarget, FString& OutDetail, FString& OutError) const
    {
        std::lock_guard<std::mutex> Lock(TextMutex);
        OutTarget = TargetName;
        OutDetail = CurrentDetail;
        OutError = ErrorMessage;
    }
};

struct FAssetImportOptions
{
    bool bGenerateLODs = true;
    bool bBuildMeshlets = true;
    bool bConvertToUECoords = true; // Convert Y-Up meters -> UE Left-Handed Z-Up (1 unit = 1 cm)
    float UniformScale = 100.0f;    // Default: Assimp 1m -> Unicorn 100cm (set 1.0f if source already in cm)
    FSceneImportProgress* Progress = nullptr;
};

class IAssetImporter
{
public:
    virtual ~IAssetImporter() = default;
    virtual bool CanImport(FStringView FilePath) const = 0;
    virtual TSharedPtr<UStaticMesh> ImportStaticMesh(const FString& FilePath, const FAssetImportOptions& Options = {}) = 0;
};

// Unified Assimp importer supporting OBJ, FBX, glTF/glb, Collada
class FAssimpImporter final : public IAssetImporter
{
public:
    bool CanImport(FStringView FilePath) const override;
    TSharedPtr<UStaticMesh> ImportStaticMesh(const FString& FilePath, const FAssetImportOptions& Options = {}) override;
};

class FTextureImporter
{
public:
    static TSharedPtr<UTexture2D> LoadTextureRGBA8(const FString& FilePath, bool bSRGB = true);
    static TSharedPtr<UTexture2D> CreateSolidColorTexture(uint8 R, uint8 G, uint8 B, uint8 A = 255, bool bSRGB = true);
};
