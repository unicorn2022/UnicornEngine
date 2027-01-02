#pragma once

#include "RDGBuilder.h"
#include "Localization/LocalizationManager.h"

enum class EPassPinDirection : uint8
{
    Input = 0,
    Output
};

enum class EPassResourceKind : uint8
{
    Texture2D = 0,
    Texture3D,
    TextureCube,
    Buffer,
    AccelerationStructure
};

struct FPassPinDesc
{
    FString Name;                   // Stable internal identifier for graph serialization
    FText DisplayName;              // Localized UI label (default Simplified Chinese)
    FText Description;
    EPassPinDirection Direction = EPassPinDirection::Input;
    EPassResourceKind Kind = EPassResourceKind::Texture2D;
    EPixelFormat Format = EPixelFormat::Unknown;
    float ResolutionScale = 1.0f;
    bool bOptional = false;
};

struct FPassPrivateResourceDesc
{
    FString Name;
    FText DisplayName;
    EPassResourceKind Kind = EPassResourceKind::Texture2D;
    FString SpecSummary;
    uint64 CpuMemoryBytes = 0;
    uint64 GpuMemoryBytes = 0;
    bool bPersistentAcrossFrames = true;
};

struct FPassMemoryFootprint
{
    uint64 CpuPersistentBytes = 0;
    uint64 GpuPersistentBytes = 0;
    uint64 GpuTransientEstBytes = 0;
};

struct FRenderPassDesc
{
    FString TypeName;               // Unique implementation ID (e.g. "GPUDrivenVisibilityPass")
    FString StageId;                // Fixed stage slot ID (e.g. "Visibility", "GlobalIllumination")
    FText DisplayName;
    FText Category;
    FText BriefDescription;
    FText DetailedTooltip;
    bool bIsNullImplementation = false;
    TArray<FPassPinDesc> Inputs;
    TArray<FPassPinDesc> Outputs;
    TArray<FPassPrivateResourceDesc> PrivateResources;
};

enum class ERenderPipelineMode : uint8
{
    Rasterization = 0,
    RayTracing    = 1
};

enum class EPipelineDomain : uint8
{
    Rasterization = 0,
    RayTracing    = 1,
    Shared        = 2
};

inline bool IsStageActiveInMode(EPipelineDomain Domain, ERenderPipelineMode Mode)
{
    return (Domain == EPipelineDomain::Shared) ||
           (Domain == EPipelineDomain::Rasterization && Mode == ERenderPipelineMode::Rasterization) ||
           (Domain == EPipelineDomain::RayTracing    && Mode == ERenderPipelineMode::RayTracing);
}

struct FRenderStageSlot
{
    FString StageId;
    FText DisplayName;
    bool bAllowNullImplementation = true;
    EPipelineDomain Domain = EPipelineDomain::Rasterization;
    FString DefaultPassTypeName;
    TArray<FString> AvailablePassTypeNames;
    uint32 TierIndex = 0;
    ERHIQueueType PreferredQueue = ERHIQueueType::Graphics;
};

// Base interface for all introspectable render graph algorithm modules
class FRenderPass
{
public:
    virtual ~FRenderPass() = default;
    virtual const FRenderPassDesc& GetDesc() const = 0;
    virtual FPassMemoryFootprint GetMemoryFootprint(const FIntPoint& ViewportSize) const = 0;
    virtual void ResetHistoryResources() {}
    virtual void OnDrawInspectorUI() {}
};

// Zero-cost pass-through implementation for disabled optional stages
class FNullRenderPass final : public FRenderPass
{
public:
    explicit FNullRenderPass(FString InStageId, FText InDisplayName = LOCTEXT("Stage_NullPass", "空实现 (关闭 / 零开销直通)"));
    const FRenderPassDesc& GetDesc() const override { return Desc; }
    FPassMemoryFootprint GetMemoryFootprint(const FIntPoint& /*ViewportSize*/) const override { return {}; }

private:
    FRenderPassDesc Desc;
};

// Global registry of fixed render stage slots and their selectable implementations
class FRenderStageRegistry
{
public:
    static FRenderStageRegistry& Get();

    void RegisterStageSlot(const FRenderStageSlot& Slot);
    void RegisterPassImplementation(const FString& StageId, const FString& PassTypeName);

    const FRenderStageSlot* FindStageSlot(const FString& StageId) const;
    const TArray<FRenderStageSlot>& GetAllStageSlots() const { return OrderedSlots; }
    void Clear();

private:
    TArray<FRenderStageSlot> OrderedSlots;
    TMap<FString, size_t> SlotIndexMap;
};

struct FStageConfigEntry
{
    FString ImplTypeName;
    float PosX = 0.0f;
    float PosY = 0.0f;
};

struct FRenderGraphEdge
{
    FString FromStage;
    FString FromPin;
    FString ToStage;
    FString ToPin;

    bool operator==(const FRenderGraphEdge& Other) const
    {
        return FromStage == Other.FromStage && FromPin == Other.FromPin &&
               ToStage == Other.ToStage && ToPin == Other.ToPin;
    }
};

// Directed-edge .ugraph asset storing each stage's selected implementation, canvas pos,
// and explicit (FromStage.FromPin -> ToStage.ToPin) topology edges.
// Thread-safe across GT/UI mutations and RT frame snapshots.
class FRenderGraphAsset
{
public:
    uint32 GraphVersion = 2;
    FString Name = "Default";

    bool LoadFromFile(const FString& FilePath);
    bool SaveToFile(const FString& FilePath) const;

    void ResetStages(TMap<FString, FStageConfigEntry> NewStages);
    void SetStageImpl(const FString& StageId, const FString& ImplTypeName);
    FString GetStageImpl(const FString& StageId, const FString& Fallback = "NullRenderPass") const;
    bool HasStage(const FString& StageId) const;
    bool GetStagePos(const FString& StageId, float& OutX, float& OutY) const;
    void SetStagePos(const FString& StageId, float PosX, float PosY);
    void EnsureStageEntry(const FString& StageId, const FString& ImplTypeName, float PosX, float PosY);
    void SetPipelineMode(ERenderPipelineMode InMode);
    ERenderPipelineMode GetPipelineMode() const;
    TMap<FString, FStageConfigEntry> SnapshotStages() const;
    TMap<FString, FString> SnapshotStageImpls() const;

    // Directed-edge pin topology (GraphVersion >= 2)
    void SetEdges(TArray<FRenderGraphEdge> NewEdges);
    TArray<FRenderGraphEdge> SnapshotEdges() const;
    bool HasEdges() const;
    static TArray<FRenderGraphEdge> BuildDefaultEdges(ERenderPipelineMode Mode);
    TArray<FString> ComputeTopologicalStageOrder(
        const TArray<FString>& CandidateStages,
        bool* bOutHadCycle = nullptr) const;
    static FString MakePinKey(const FString& StageId, const FString& PinName)
    {
        return StageId + "." + PinName;
    }

private:
    mutable std::mutex StagesMutex;
    ERenderPipelineMode PipelineMode = ERenderPipelineMode::Rasterization;
    TMap<FString, FStageConfigEntry> Stages;
    TArray<FRenderGraphEdge> Edges;
};
