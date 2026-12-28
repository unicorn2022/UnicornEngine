#pragma once

#include "StaticMesh.h"
#include "Logging/LogMacros.h"

#include <array>
#include <chrono>

DECLARE_LOG_CATEGORY_EXTERN(LogAssetCore, Log);

enum class ESceneImportStage : uint8
{
    ParsingScene = 0,
    HashingAndCache,
    ParsingGeometry,
    BuildingGeometry,
    OptimizingMeshlets,
    GeneratingLODs,
    SavingCache,
    DecodingTextures,
    UploadingToGPU,
    Finalizing,
    Count
};

enum class EImportStageStatus : uint8
{
    Pending = 0,
    Running,
    Completed,
    SkippedCached,
    Cancelled,
    Failed
};

inline float GetImportStageWeight(ESceneImportStage Stage)
{
    switch (Stage)
    {
    case ESceneImportStage::ParsingScene:       return 0.02f;
    case ESceneImportStage::HashingAndCache:    return 0.05f;
    case ESceneImportStage::ParsingGeometry:    return 0.25f;
    case ESceneImportStage::BuildingGeometry:   return 0.14f;
    case ESceneImportStage::OptimizingMeshlets: return 0.16f;
    case ESceneImportStage::GeneratingLODs:     return 0.10f;
    case ESceneImportStage::SavingCache:        return 0.05f;
    case ESceneImportStage::DecodingTextures:   return 0.12f;
    case ESceneImportStage::UploadingToGPU:     return 0.09f;
    case ESceneImportStage::Finalizing:         return 0.02f;
    default:                                    return 0.0f;
    }
}

inline const char* GetImportStageDebugName(ESceneImportStage Stage)
{
    switch (Stage)
    {
    case ESceneImportStage::ParsingScene:       return "ParsingScene";
    case ESceneImportStage::HashingAndCache:    return "HashingAndCache";
    case ESceneImportStage::ParsingGeometry:    return "ParsingGeometry";
    case ESceneImportStage::BuildingGeometry:   return "BuildingGeometry";
    case ESceneImportStage::OptimizingMeshlets: return "OptimizingMeshlets";
    case ESceneImportStage::GeneratingLODs:     return "GeneratingLODs";
    case ESceneImportStage::SavingCache:        return "SavingCache";
    case ESceneImportStage::DecodingTextures:   return "DecodingTextures";
    case ESceneImportStage::UploadingToGPU:     return "UploadingToGPU";
    case ESceneImportStage::Finalizing:         return "Finalizing";
    default:                                    return "Unknown";
    }
}

struct FImportStageSnapshot
{
    ESceneImportStage Stage = ESceneImportStage::ParsingScene;
    EImportStageStatus Status = EImportStageStatus::Pending;
    float Progress01 = 0.0f;
    uint64 CompletedUnits = 0;
    uint64 TotalUnits = 0;
    FString UnitLabel;
    FString Detail;
    float ElapsedSeconds = 0.0f;
};

// Thread-safe 10-stage progress & cancellation state shared between coordinator/worker threads and editor UI
struct FSceneImportProgress
{
    static constexpr size_t StageCount = static_cast<size_t>(ESceneImportStage::Count);

    struct FStageState
    {
        EImportStageStatus Status = EImportStageStatus::Pending;
        float Progress01 = 0.0f;
        uint64 CompletedUnits = 0;
        uint64 TotalUnits = 0;
        FString UnitLabel;
        FString Detail;
        std::chrono::steady_clock::time_point StartTime{};
        std::chrono::steady_clock::time_point EndTime{};
        bool bStarted = false;
        bool bEnded = false;
    };

    std::atomic<uint8> ActiveStage{ static_cast<uint8>(ESceneImportStage::ParsingScene) };
    std::atomic<bool> bCancelRequested{ false };
    std::atomic<uint32> WorkerCount{ 1 };

    mutable std::mutex StateMutex;
    FString TargetName;
    FString SourceInfo;
    FString ErrorMessage;
    std::array<FStageState, StageCount> Stages{};

    void Reset(const FString& InTargetName, const FString& InSourceInfo = "", uint32 InWorkerCount = 1)
    {
        bCancelRequested.store(false, std::memory_order_release);
        ActiveStage.store(static_cast<uint8>(ESceneImportStage::ParsingScene), std::memory_order_release);
        WorkerCount.store(std::max(1u, InWorkerCount), std::memory_order_release);

        std::lock_guard<std::mutex> Lock(StateMutex);
        TargetName = InTargetName;
        SourceInfo = InSourceInfo;
        ErrorMessage.clear();
        Stages = {};
    }

    void SetSourceInfo(const FString& InSourceInfo)
    {
        std::lock_guard<std::mutex> Lock(StateMutex);
        SourceInfo = InSourceInfo;
    }

    ESceneImportStage GetActiveStage() const
    {
        return static_cast<ESceneImportStage>(ActiveStage.load(std::memory_order_acquire));
    }

    bool IsCancelled() const
    {
        return bCancelRequested.load(std::memory_order_acquire);
    }

    void RequestCancel()
    {
        bCancelRequested.store(true, std::memory_order_release);
    }

    void BeginStage(ESceneImportStage Stage, uint64 TotalUnits = 0, const FString& UnitLabel = "", const FString& Detail = "")
    {
        const size_t Idx = static_cast<size_t>(Stage);
        if (Idx >= StageCount) return;

        ActiveStage.store(static_cast<uint8>(Stage), std::memory_order_release);
        const auto Now = std::chrono::steady_clock::now();

        std::lock_guard<std::mutex> Lock(StateMutex);
        auto& S = Stages[Idx];
        S.Status = EImportStageStatus::Running;
        S.Progress01 = 0.0f;
        S.CompletedUnits = 0;
        S.TotalUnits = TotalUnits;
        S.UnitLabel = UnitLabel;
        if (!Detail.empty())
        {
            S.Detail = Detail;
        }
        S.StartTime = Now;
        S.bStarted = true;
        S.bEnded = false;
    }

    void UpdateStage(ESceneImportStage Stage, uint64 CompletedUnits, uint64 TotalUnits, const FString& Detail = "")
    {
        const size_t Idx = static_cast<size_t>(Stage);
        if (Idx >= StageCount) return;

        std::lock_guard<std::mutex> Lock(StateMutex);
        auto& S = Stages[Idx];
        if (!S.bStarted)
        {
            S.StartTime = std::chrono::steady_clock::now();
            S.bStarted = true;
        }
        if (S.Status == EImportStageStatus::Pending)
        {
            S.Status = EImportStageStatus::Running;
        }
        S.CompletedUnits = CompletedUnits;
        S.TotalUnits = TotalUnits;
        if (TotalUnits > 0)
        {
            S.Progress01 = std::clamp(static_cast<float>(static_cast<double>(CompletedUnits) / static_cast<double>(TotalUnits)), 0.0f, 1.0f);
        }
        if (!Detail.empty())
        {
            S.Detail = Detail;
        }
    }

    void UpdateStageFraction(ESceneImportStage Stage, float Fraction01, uint64 CompletedUnits = 0, uint64 TotalUnits = 0, const FString& Detail = "")
    {
        const size_t Idx = static_cast<size_t>(Stage);
        if (Idx >= StageCount) return;

        std::lock_guard<std::mutex> Lock(StateMutex);
        auto& S = Stages[Idx];
        if (!S.bStarted)
        {
            S.StartTime = std::chrono::steady_clock::now();
            S.bStarted = true;
        }
        if (S.Status == EImportStageStatus::Pending)
        {
            S.Status = EImportStageStatus::Running;
        }
        S.Progress01 = std::clamp(Fraction01, 0.0f, 1.0f);
        if (TotalUnits > 0)
        {
            S.CompletedUnits = CompletedUnits;
            S.TotalUnits = TotalUnits;
        }
        if (!Detail.empty())
        {
            S.Detail = Detail;
        }
    }

    void CompleteStage(ESceneImportStage Stage, const FString& SummaryDetail = "")
    {
        const size_t Idx = static_cast<size_t>(Stage);
        if (Idx >= StageCount) return;

        const auto Now = std::chrono::steady_clock::now();
        std::lock_guard<std::mutex> Lock(StateMutex);
        auto& S = Stages[Idx];
        if (!S.bStarted)
        {
            S.StartTime = Now;
            S.bStarted = true;
        }
        S.Status = EImportStageStatus::Completed;
        S.Progress01 = 1.0f;
        if (S.TotalUnits > 0)
        {
            S.CompletedUnits = S.TotalUnits;
        }
        S.EndTime = Now;
        S.bEnded = true;
        if (!SummaryDetail.empty())
        {
            S.Detail = SummaryDetail;
        }
    }

    void SkipStage(ESceneImportStage Stage, const FString& ReasonDetail = "")
    {
        const size_t Idx = static_cast<size_t>(Stage);
        if (Idx >= StageCount) return;

        const auto Now = std::chrono::steady_clock::now();
        std::lock_guard<std::mutex> Lock(StateMutex);
        auto& S = Stages[Idx];
        S.Status = EImportStageStatus::SkippedCached;
        S.Progress01 = 1.0f;
        S.StartTime = Now;
        S.EndTime = Now;
        S.bStarted = true;
        S.bEnded = true;
        if (!ReasonDetail.empty())
        {
            S.Detail = ReasonDetail;
        }
    }

    void FailStage(ESceneImportStage Stage, const FString& InError)
    {
        const size_t Idx = static_cast<size_t>(Stage);
        if (Idx >= StageCount) return;

        const auto Now = std::chrono::steady_clock::now();
        std::lock_guard<std::mutex> Lock(StateMutex);
        auto& S = Stages[Idx];
        if (!S.bStarted)
        {
            S.StartTime = Now;
            S.bStarted = true;
        }
        S.Status = EImportStageStatus::Failed;
        S.EndTime = Now;
        S.bEnded = true;
        S.Detail = InError;
        ErrorMessage = InError;
    }

    void MarkCancelledRemaining()
    {
        const auto Now = std::chrono::steady_clock::now();
        std::lock_guard<std::mutex> Lock(StateMutex);
        for (auto& S : Stages)
        {
            if (S.Status == EImportStageStatus::Running)
            {
                S.Status = EImportStageStatus::Cancelled;
                S.EndTime = Now;
                S.bEnded = true;
            }
        }
    }

    void GetSnapshot(
        FString& OutTarget,
        FString& OutSourceInfo,
        FString& OutError,
        TArray<FImportStageSnapshot>& OutStages,
        float& OutOverallProgress,
        ESceneImportStage& OutActiveStage,
        uint32& OutWorkerCount) const
    {
        const auto Now = std::chrono::steady_clock::now();
        std::lock_guard<std::mutex> Lock(StateMutex);

        OutTarget = TargetName;
        OutSourceInfo = SourceInfo;
        OutError = ErrorMessage;
        OutActiveStage = GetActiveStage();
        OutWorkerCount = WorkerCount.load(std::memory_order_acquire);

        OutStages.resize(StageCount);
        float WeightedSum = 0.0f;
        float TotalWeight = 0.0f;
        for (size_t i = 0; i < StageCount; ++i)
        {
            const ESceneImportStage St = static_cast<ESceneImportStage>(i);
            const auto& S = Stages[i];
            auto& Dst = OutStages[i];
            Dst.Stage = St;
            Dst.Status = S.Status;
            Dst.Progress01 = S.Progress01;
            Dst.CompletedUnits = S.CompletedUnits;
            Dst.TotalUnits = S.TotalUnits;
            Dst.UnitLabel = S.UnitLabel;
            Dst.Detail = S.Detail;
            if (S.bStarted)
            {
                const auto RefEnd = S.bEnded ? S.EndTime : Now;
                Dst.ElapsedSeconds = std::max(0.0f, std::chrono::duration<float>(RefEnd - S.StartTime).count());
            }
            else
            {
                Dst.ElapsedSeconds = 0.0f;
            }

            const float W = GetImportStageWeight(St);
            TotalWeight += W;
            WeightedSum += W * std::clamp(S.Progress01, 0.0f, 1.0f);
        }

        OutOverallProgress = (TotalWeight > 0.0f) ? std::clamp(WeightedSum / TotalWeight, 0.0f, 1.0f) : 0.0f;
    }

    void LogSummary() const
    {
        FString Target, SrcInfo, Err;
        TArray<FImportStageSnapshot> Snaps;
        float Overall = 0.0f;
        ESceneImportStage Active = ESceneImportStage::ParsingScene;
        uint32 Workers = 1;
        GetSnapshot(Target, SrcInfo, Err, Snaps, Overall, Active, Workers);

        float TotalSec = 0.0f;
        for (const auto& S : Snaps) TotalSec += S.ElapsedSeconds;

        UNICORN_LOG(LogAssetCore, Display,
            "场景导入阶段汇总 [%s] (%s, 并行线程=%u, 总阶段耗时=%.2fs):",
            Target.c_str(), SrcInfo.c_str(), Workers, TotalSec);
        for (const auto& S : Snaps)
        {
            const char* StatusStr = "PENDING";
            switch (S.Status)
            {
            case EImportStageStatus::Running:       StatusStr = "RUNNING"; break;
            case EImportStageStatus::Completed:     StatusStr = "DONE"; break;
            case EImportStageStatus::SkippedCached: StatusStr = "CACHED/SKIP"; break;
            case EImportStageStatus::Cancelled:     StatusStr = "CANCEL"; break;
            case EImportStageStatus::Failed:        StatusStr = "FAIL"; break;
            default: break;
            }
            UNICORN_LOG(LogAssetCore, Display, "  - %-18s [%-11s] %6.2fs  %s",
                GetImportStageDebugName(S.Stage), StatusStr, S.ElapsedSeconds, S.Detail.c_str());
        }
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

// Unified Assimp importer supporting FBX, glTF/glb, Collada (and OBJ fallback; .obj routes to FParallelObjImporter first)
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
    static bool SavePNG(const FString& FilePath, uint32 Width, uint32 Height, const uint8* RGBA8Data);
};
