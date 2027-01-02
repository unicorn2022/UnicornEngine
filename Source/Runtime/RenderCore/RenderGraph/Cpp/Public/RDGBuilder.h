#pragma once

#include "RHICommandList.h"
#include "Logging/LogMacros.h"

DECLARE_LOG_CATEGORY_EXTERN(LogRDG, Log);

struct FRDGTextureHandle
{
    uint32 Index = UINT32_MAX;
    bool IsValid() const { return Index != UINT32_MAX; }
    bool operator==(const FRDGTextureHandle& Other) const = default;
};

struct FRDGBufferHandle
{
    uint32 Index = UINT32_MAX;
    bool IsValid() const { return Index != UINT32_MAX; }
    bool operator==(const FRDGBufferHandle& Other) const = default;
};

struct FRDGTextureSubresourceRange
{
    uint32 BaseMipLevel = 0;
    uint32 MipLevelCount = UINT32_MAX;
    uint32 BaseArrayLayer = 0;
    uint32 ArrayLayerCount = UINT32_MAX;

    bool IsWholeResource() const
    {
        return BaseMipLevel == 0 && MipLevelCount == UINT32_MAX &&
               BaseArrayLayer == 0 && ArrayLayerCount == UINT32_MAX;
    }
    bool operator==(const FRDGTextureSubresourceRange& Other) const = default;
};

struct FRDGTextureUsage
{
    FRDGTextureHandle Texture;
    ERHIAccess Access = ERHIAccess::Unknown;
    FRDGTextureSubresourceRange SubresourceRange{};
};

struct FRDGBufferUsage
{
    FRDGBufferHandle Buffer;
    ERHIAccess Access = ERHIAccess::Unknown;
};

// Simple transient texture pool reusing non-overlapping textures by (W, H, Format, Usage)
// and retaining each pooled texture's LastAccess to avoid unnecessary ALL_COMMANDS barriers.
class FRDGTexturePool
{
public:
    FRHITextureRef Acquire(const FRHITextureDesc& Desc, ERHIAccess* OutLastAccess = nullptr);
    void Release(const FRHITextureRef& Texture, ERHIAccess CurrentAccess = ERHIAccess::Unknown);
    FRHIMemoryHeapRef AcquireAliasingHeap(uint32 MemoryTypeBits, uint64 MinSizeBytes, uint64 Alignment);
    FRHITextureRef AcquireAliasedTexture(const FRHIMemoryHeapRef& Heap, uint64 OffsetBytes, const FRHITextureDesc& Desc);
    void SetAliasedHeapPeakBytes(uint64 Bytes) { AliasedHeapPeakBytes = std::max(AliasedHeapPeakBytes, Bytes); }
    void BeginFrame(uint64 FrameNumber);
    uint32 SweepExpired(uint64 MaxUnusedFrames = 120);
    void ResetAll();

    uint64 GetTransientPeakBytes() const { return std::max(TransientPeakBytes, AliasedHeapPeakBytes); }
    uint64 GetAliasedHeapPeakBytes() const { return AliasedHeapPeakBytes; }
    uint32 GetReusedAllocationCount() const { return ReusedCount; }
    uint32 GetTotalCreatedCount() const { return CreatedCount; }
    uint32 GetEntryCount() const { return static_cast<uint32>(Entries.size() + AliasedEntries.size()); }

    static uint64 EstimateTextureBytes(const FRHITextureDesc& Desc);

private:
    struct FPoolEntry
    {
        FRHITextureRef Texture;
        uint64 Bytes = 0;
        ERHIAccess LastAccess = ERHIAccess::Unknown;
        uint64 LastUsedFrame = 0;
        bool bInUse = false;
    };

    struct FAliasedHeapEntry
    {
        uint32 MemoryTypeBits = 0;
        FRHIMemoryHeapRef Heap;
    };

    struct FAliasedTexEntry
    {
        const FRHIMemoryHeap* HeapPtr = nullptr;
        uint64 OffsetBytes = 0;
        FRHITextureDesc Desc;
        FRHITextureRef Texture;
        uint64 LastUsedFrame = 0;
    };

    TArray<FPoolEntry> Entries;
    TArray<FAliasedHeapEntry> AliasingHeaps;
    TArray<FAliasedTexEntry> AliasedEntries;
    uint64 CurrentFrame = 0;
    uint64 CurrentInUseBytes = 0;
    uint64 TransientPeakBytes = 0;
    uint64 AliasedHeapPeakBytes = 0;
    uint32 ReusedCount = 0;
    uint32 CreatedCount = 0;
};

// Simple transient buffer pool reusing non-overlapping buffers by (SizeBytes, Usage)
class FRDGBufferPool
{
public:
    FRHIBufferRef Acquire(const FRHIBufferDesc& Desc, ERHIAccess* OutLastAccess = nullptr);
    void Release(const FRHIBufferRef& Buffer, ERHIAccess CurrentAccess = ERHIAccess::Unknown);
    FRHIMemoryHeapRef AcquireAliasingHeap(uint32 MemoryTypeBits, uint64 MinSizeBytes, uint64 Alignment);
    FRHIBufferRef AcquireAliasedBuffer(const FRHIMemoryHeapRef& Heap, uint64 OffsetBytes, const FRHIBufferDesc& Desc);
    void SetAliasedHeapPeakBytes(uint64 Bytes) { AliasedHeapPeakBytes = std::max(AliasedHeapPeakBytes, Bytes); }
    void BeginFrame(uint64 FrameNumber);
    uint32 SweepExpired(uint64 MaxUnusedFrames = 120);
    void ResetAll();

    uint64 GetTransientPeakBytes() const { return std::max(TransientPeakBytes, AliasedHeapPeakBytes); }
    uint64 GetAliasedHeapPeakBytes() const { return AliasedHeapPeakBytes; }
    uint32 GetEntryCount() const { return static_cast<uint32>(Entries.size() + AliasedEntries.size()); }

private:
    struct FPoolEntry
    {
        FRHIBufferRef Buffer;
        uint64 Bytes = 0;
        EBufferUsageFlags Usage = EBufferUsageFlags::None;
        ERHIAccess LastAccess = ERHIAccess::Unknown;
        uint64 LastUsedFrame = 0;
        bool bInUse = false;
    };

    struct FAliasedHeapEntry
    {
        uint32 MemoryTypeBits = 0;
        FRHIMemoryHeapRef Heap;
    };

    struct FAliasedBufEntry
    {
        const FRHIMemoryHeap* HeapPtr = nullptr;
        uint64 OffsetBytes = 0;
        FRHIBufferDesc Desc;
        FRHIBufferRef Buffer;
        uint64 LastUsedFrame = 0;
    };

    TArray<FPoolEntry> Entries;
    TArray<FAliasedHeapEntry> AliasingHeaps;
    TArray<FAliasedBufEntry> AliasedEntries;
    uint64 CurrentFrame = 0;
    uint64 CurrentInUseBytes = 0;
    uint64 TransientPeakBytes = 0;
    uint64 AliasedHeapPeakBytes = 0;
};

struct FRDGPassExecuteContext
{
    FRHICommandList& RHICmdList;
    std::function<FRHITextureRef(FRDGTextureHandle)> ResolveTextureFn;
    std::function<FRHIBufferRef(FRDGBufferHandle)> ResolveBufferFn;

    FRHITextureRef GetTexture(FRDGTextureHandle Handle) const
    {
        return ResolveTextureFn ? ResolveTextureFn(Handle) : nullptr;
    }

    FRHIBufferRef GetBuffer(FRDGBufferHandle Handle) const
    {
        return ResolveBufferFn ? ResolveBufferFn(Handle) : nullptr;
    }
};

struct FRDGCompiledPassNode
{
    uint32 PassIndex = 0;
    FString Name;
    bool bCulled = false;
    TArray<FString> ReadResources;
    TArray<FString> WriteResources;
    TArray<uint32> DependsOnPasses;
};

enum class ERDGPassExecKind : uint8
{
    Empty = 0,
    Raster,
    Compute,
    RasterAndCompute,
    Transfer,
    Native
};

struct FRDGPassResourceRef
{
    FString Name;
    bool bIsTexture = true;
    bool bIsTransient = false;
    bool bIsAliased = false;
    EPixelFormat Format = EPixelFormat::Unknown;
    uint32 Width = 0;
    uint32 Height = 0;
    uint32 Depth = 1;
    uint32 MipLevels = 1;
    uint32 ArrayLayers = 1;
    uint64 SizeBytes = 0;
    ERHIAccess Access = ERHIAccess::Unknown;
    FString SnapshotKey;
};

struct FRDGExecutedPassInfo
{
    uint32 ExecutionOrderIndex = 0;
    FString StageId;
    FString PassName;
    FString TimestampKey;
    ERDGPassExecKind ExecKind = ERDGPassExecKind::Empty;
    uint32 RenderPassCount = 0;
    uint32 DrawCalls = 0;
    uint32 Dispatches = 0;
    uint32 TransferOps = 0;
    uint64 TransientBytes = 0;
    uint64 PersistentBytes = 0;
    TArray<FRDGPassResourceRef> Inputs;
    TArray<FRDGPassResourceRef> Outputs;
    TArray<FRHISubOpRecord> SubOps;
};

struct FRDGExecutedFrameReport
{
    uint64 FrameIndex = 0;
    uint32 ActivePassCount = 0;
    uint32 CulledPassCount = 0;
    uint64 PeakTransientBytes = 0;
    uint64 AliasedSavedBytes = 0;
    TArray<FRDGExecutedPassInfo> Passes;
};

class IRDGPassSnapshotHook
{
public:
    virtual ~IRDGPassSnapshotHook() = default;
    virtual bool ShouldCapturePass(uint32 ExecOrderIdx, const FString& StageId, const FString& PassName) const = 0;
    virtual void CaptureTexture(
        FRHICommandList& RHICmdList,
        const FString& SnapshotKey,
        const FRHITextureRef& Texture,
        const FRHITextureDesc& Desc,
        ERHIAccess& InOutCurrentAccess,
        bool bIsOutput,
        bool bMip0Only = false) = 0;
    virtual bool ShouldCaptureBuffer(const FString& /*SnapshotKey*/) const { return false; }
    virtual void CaptureBuffer(
        FRHICommandList& /*RHICmdList*/,
        const FString& /*SnapshotKey*/,
        const FRHIBufferRef& /*Buffer*/,
        const FRHIBufferDesc& /*Desc*/,
        ERHIAccess& /*InOutCurrentAccess*/,
        bool /*bIsOutput*/) {}
};

struct FRDGCompiledGraphSnapshot
{
    uint64 FrameIndex = 0;
    uint32 ActivePassCount = 0;
    uint32 CulledPassCount = 0;
    uint64 PeakTransientBytes = 0;
    TArray<FRDGCompiledPassNode> Passes;
};

// Render Dependency Graph builder:
// - Automatic Dead-Pass Culling (Textures & Buffers)
// - First-class Texture + Buffer RAW/WAW/WAR dependency tracking
// - Automatic UAV-to-UAV & write-to-write barrier detection
// - Per-pass batched vkCmdPipelineBarrier2 submission (FRHIBarrierBatch)
// - Transient texture/buffer lifetime analysis & pool reuse with LastAccess memory
// - Optional per-pass GPU timestamp profiling
class FRDGBuilder
{
public:
    explicit FRDGBuilder(FRDGTexturePool* InExternalPool = nullptr, bool bInEnableTimestamps = true, FRDGBufferPool* InExternalBufferPool = nullptr);

    static bool IsWriteAccess(ERHIAccess Access);
    static bool NeedsBarrier(ERHIAccess Before, ERHIAccess After);

    FRDGTextureHandle CreateTexture(const FString& Name, const FRHITextureDesc& Desc);
    FRDGTextureHandle RegisterExternalTexture(const FString& Name, const FRHITextureRef& Texture, ERHIAccess InitialAccess);
    void QueueTextureExtraction(FRDGTextureHandle Handle, ERHIAccess FinalAccess);

    FRDGBufferHandle CreateBuffer(const FString& Name, const FRHIBufferDesc& Desc);
    FRDGBufferHandle RegisterExternalBuffer(const FString& Name, const FRHIBufferRef& Buffer, ERHIAccess InitialAccess);
    void QueueBufferExtraction(FRDGBufferHandle Handle, ERHIAccess FinalAccess);

    using FPassExecuteFunc = std::function<void(FRDGPassExecuteContext&)>;

    void AddPass(
        const FString& Name,
        const TArray<FRDGTextureUsage>& Reads,
        const TArray<FRDGTextureUsage>& Writes,
        FPassExecuteFunc ExecuteFn,
        bool bNeverCull = false);

    void AddPass(
        const FString& Name,
        const TArray<FRDGTextureUsage>& TexReads,
        const TArray<FRDGTextureUsage>& TexWrites,
        const TArray<FRDGBufferUsage>& BufReads,
        const TArray<FRDGBufferUsage>& BufWrites,
        FPassExecuteFunc ExecuteFn,
        bool bNeverCull = false);

    void Compile();
    void Execute(FRHICommandList& RHICmdList);

    FRHITextureRef ResolveTexture(FRDGTextureHandle Handle) const;
    FRHITextureDesc GetTextureDesc(FRDGTextureHandle Handle) const
    {
        return (Handle.IsValid() && Handle.Index < Textures.size()) ? Textures[Handle.Index].Desc : FRHITextureDesc{};
    }
    FRHIBufferRef ResolveBuffer(FRDGBufferHandle Handle) const;
    uint32 GetCulledPassCount() const { return CulledPassCount; }
    uint32 GetExecutedPassCount() const { return ExecutedPassCount; }
    uint64 GetPeakTransientBytes() const { return ActivePool ? ActivePool->GetTransientPeakBytes() : 0; }
    uint64 GetAliasedSavedBytes() const { return AliasedSavedBytes; }
    uint32 GetEmittedBarrierCount() const { return EmittedBarrierCount; }
    const TArray<uint32>& GetExecutionOrder() const { return ExecutionOrder; }
    static void SetAliasingEnabled(bool bEnable) { bEnableAliasing = bEnable; }
    static bool IsAliasingEnabled() { return bEnableAliasing; }
    bool WasPassCulled(const FString& PassName) const;
    bool DoesPassDependOn(const FString& PassName, const FString& DependencyName) const;
    void SetCurrentStage(const FString& StageId) { CurrentStageId = StageId; }
    const FString& GetCurrentStage() const { return CurrentStageId; }
    void SetCurrentQueue(ERHIQueueType Queue) { CurrentQueueType = Queue; }
    ERHIQueueType GetCurrentQueue() const { return CurrentQueueType; }
    uint32 GetCompiledSplitBarrierCount() const { return CompiledSplitBarrierCount; }
    uint32 GetCompiledCrossQueueSyncCount() const { return CompiledCrossQueueSyncCount; }
    void SetPassSnapshotHook(IRDGPassSnapshotHook* Hook) { PassSnapshotHook = Hook; }
    const FRDGExecutedFrameReport& GetExecutedFrameReport() const { return ExecutedReport; }

    struct FRDGStageScope
    {
        FRDGBuilder& Builder;
        FString PrevStageId;
        ERHIQueueType PrevQueue;

        FRDGStageScope(FRDGBuilder& InBuilder, const FString& InStageId, ERHIQueueType InQueue = ERHIQueueType::Graphics)
            : Builder(InBuilder), PrevStageId(InBuilder.GetCurrentStage()), PrevQueue(InBuilder.GetCurrentQueue())
        {
            Builder.SetCurrentStage(InStageId);
            Builder.SetCurrentQueue(InQueue);
        }

        ~FRDGStageScope()
        {
            Builder.SetCurrentStage(PrevStageId);
            Builder.SetCurrentQueue(PrevQueue);
        }
    };

    FRDGCompiledGraphSnapshot CaptureCompiledGraph(uint64 FrameIndex = 0) const;

private:
    struct FSubresourceKey
    {
        uint32 Mip = 0;
        uint32 Layer = 0;
        bool operator==(const FSubresourceKey& Other) const = default;
    };

    struct FSubresourceDepTrack
    {
        FSubresourceKey Key;
        int32 LastWriterPass = -1;
        TArray<uint32> LastReaderPasses;
    };

    struct FCompiledTexAliasItem
    {
        uint32 TexIdx = 0;
        uint64 OffsetBytes = 0;
        ERHIAccess PrevAccess = ERHIAccess::Unknown;
    };

    struct FCompiledTexAliasBucket
    {
        uint32 MemTypeBits = 0;
        uint64 MaxAlignment = 65536;
        uint64 PeakBytes = 0;
        TArray<FCompiledTexAliasItem> Items;
    };

    struct FCompiledBufAliasItem
    {
        uint32 BufIdx = 0;
        uint64 OffsetBytes = 0;
        ERHIAccess PrevAccess = ERHIAccess::Unknown;
    };

    struct FCompiledBufAliasBucket
    {
        uint32 MemTypeBits = 0;
        uint64 MaxAlignment = 65536;
        uint64 PeakBytes = 0;
        TArray<FCompiledBufAliasItem> Items;
    };

    struct FTextureRecord
    {
        FString Name;
        FRHITextureDesc Desc;
        FRHITextureRef PhysicalTexture;
        ERHIAccess InitialAccess = ERHIAccess::Unknown;
        ERHIAccess CurrentAccess = ERHIAccess::Unknown;
        ERHIAccess ExtractFinalAccess = ERHIAccess::Unknown;
        bool bUseSubresourceStates = false;
        TArray<std::pair<FSubresourceKey, ERHIAccess>> SubresourceStates;
        bool bHasSubresourceDeps = false;
        TArray<FSubresourceDepTrack> SubresourceDeps;
        bool bExternal = false;
        bool bExtract = false;
        bool bAliased = false;
        bool bPendingAliasingBarrier = false;
        ERHIAccess AliasPrevAccess = ERHIAccess::Unknown;
        uint64 AliasOffsetBytes = 0;
        int32 FirstPass = INT32_MAX;
        int32 LastPass = -1;
        int32 LastWriterPass = -1;
        TArray<uint32> LastReaderPasses;
        bool bLive = false;
    };

    struct FBufferRecord
    {
        FString Name;
        FRHIBufferDesc Desc;
        FRHIBufferRef PhysicalBuffer;
        ERHIAccess InitialAccess = ERHIAccess::Unknown;
        ERHIAccess CurrentAccess = ERHIAccess::Unknown;
        ERHIAccess ExtractFinalAccess = ERHIAccess::Unknown;
        bool bExternal = false;
        bool bExtract = false;
        bool bAliased = false;
        bool bPendingAliasingBarrier = false;
        ERHIAccess AliasPrevAccess = ERHIAccess::Unknown;
        uint64 AliasOffsetBytes = 0;
        int32 FirstPass = INT32_MAX;
        int32 LastPass = -1;
        int32 LastWriterPass = -1;
        TArray<uint32> LastReaderPasses;
        bool bLive = false;
    };

    struct FPassRecord
    {
        FString Name;
        FString StageId;
        ERHIQueueType Queue = ERHIQueueType::Graphics;
        uint64 WaitOtherQueueTimeline = 0;
        ERHIQueueType WaitSourceQueue = ERHIQueueType::Graphics;
        uint64 SignalOwnQueueTimeline = 0;
        uint32 SplitProducerCount = 0;
        FString TimestampKey;
        TArray<FRDGTextureUsage> Reads;
        TArray<FRDGTextureUsage> Writes;
        TArray<FRDGBufferUsage> BufferReads;
        TArray<FRDGBufferUsage> BufferWrites;
        FPassExecuteFunc ExecuteFn;
        bool bNeverCull = false;
        bool bCulled = false;
        TArray<uint32> DependsOnPasses;
    };

    TArray<FTextureRecord> Textures;
    TArray<FBufferRecord> Buffers;
    TArray<FPassRecord> Passes;
    TArray<FRHITextureRef> AcquiredThisFrame;
    FRDGTexturePool OwnedPool;
    FRDGTexturePool* ActivePool = nullptr;
    FRDGBufferPool OwnedBufferPool;
    FRDGBufferPool* ActiveBufferPool = nullptr;
    TArray<uint32> ExecutionOrder;
    TArray<FCompiledTexAliasBucket> CompiledTexAliasBuckets;
    TArray<FCompiledBufAliasBucket> CompiledBufAliasBuckets;
    uint64 CompiledTexAliasedPeakBytes = 0;
    uint64 CompiledBufAliasedPeakBytes = 0;
    bool bEnableTimestamps = true;
    bool bCompiled = false;
    bool bHasDependencyCycle = false;
    uint32 CulledPassCount = 0;
    uint32 ExecutedPassCount = 0;
    uint32 EmittedBarrierCount = 0;
    uint64 AliasedSavedBytes = 0;
    FString CurrentStageId;
    ERHIQueueType CurrentQueueType = ERHIQueueType::Graphics;
    uint32 CompiledSplitBarrierCount = 0;
    uint32 CompiledCrossQueueSyncCount = 0;
    IRDGPassSnapshotHook* PassSnapshotHook = nullptr;
    FRDGExecutedFrameReport ExecutedReport;
    inline static bool bEnableAliasing = true;
};
