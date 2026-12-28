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

struct FRDGTextureUsage
{
    FRDGTextureHandle Texture;
    ERHIAccess Access = ERHIAccess::Unknown;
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
    void ResetAll();

    uint64 GetTransientPeakBytes() const { return TransientPeakBytes; }
    uint32 GetReusedAllocationCount() const { return ReusedCount; }
    uint32 GetTotalCreatedCount() const { return CreatedCount; }

    static uint64 EstimateTextureBytes(const FRHITextureDesc& Desc);

private:
    struct FPoolEntry
    {
        FRHITextureRef Texture;
        uint64 Bytes = 0;
        ERHIAccess LastAccess = ERHIAccess::Unknown;
        bool bInUse = false;
    };

    TArray<FPoolEntry> Entries;
    uint64 CurrentInUseBytes = 0;
    uint64 TransientPeakBytes = 0;
    uint32 ReusedCount = 0;
    uint32 CreatedCount = 0;
};

// Simple transient buffer pool reusing non-overlapping buffers by (SizeBytes, Usage)
class FRDGBufferPool
{
public:
    FRHIBufferRef Acquire(const FRHIBufferDesc& Desc, ERHIAccess* OutLastAccess = nullptr);
    void Release(const FRHIBufferRef& Buffer, ERHIAccess CurrentAccess = ERHIAccess::Unknown);
    void ResetAll();

    uint64 GetTransientPeakBytes() const { return TransientPeakBytes; }

private:
    struct FPoolEntry
    {
        FRHIBufferRef Buffer;
        uint64 Bytes = 0;
        EBufferUsageFlags Usage = EBufferUsageFlags::None;
        ERHIAccess LastAccess = ERHIAccess::Unknown;
        bool bInUse = false;
    };

    TArray<FPoolEntry> Entries;
    uint64 CurrentInUseBytes = 0;
    uint64 TransientPeakBytes = 0;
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
    explicit FRDGBuilder(FRDGTexturePool* InExternalPool = nullptr, bool bInEnableTimestamps = true);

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
    FRHIBufferRef ResolveBuffer(FRDGBufferHandle Handle) const;
    uint32 GetCulledPassCount() const { return CulledPassCount; }
    uint32 GetExecutedPassCount() const { return ExecutedPassCount; }
    uint64 GetPeakTransientBytes() const { return ActivePool ? ActivePool->GetTransientPeakBytes() : 0; }
    bool WasPassCulled(const FString& PassName) const;
    bool DoesPassDependOn(const FString& PassName, const FString& DependencyName) const;
    FRDGCompiledGraphSnapshot CaptureCompiledGraph(uint64 FrameIndex = 0) const;

private:
    struct FTextureRecord
    {
        FString Name;
        FRHITextureDesc Desc;
        FRHITextureRef PhysicalTexture;
        ERHIAccess InitialAccess = ERHIAccess::Unknown;
        ERHIAccess CurrentAccess = ERHIAccess::Unknown;
        ERHIAccess ExtractFinalAccess = ERHIAccess::Unknown;
        bool bExternal = false;
        bool bExtract = false;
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
        int32 FirstPass = INT32_MAX;
        int32 LastPass = -1;
        int32 LastWriterPass = -1;
        TArray<uint32> LastReaderPasses;
        bool bLive = false;
    };

    struct FPassRecord
    {
        FString Name;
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
    FRDGBufferPool BufferPool;
    bool bEnableTimestamps = true;
    bool bCompiled = false;
    uint32 CulledPassCount = 0;
    uint32 ExecutedPassCount = 0;
};
