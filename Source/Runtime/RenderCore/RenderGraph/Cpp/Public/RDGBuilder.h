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

struct FRDGTextureUsage
{
    FRDGTextureHandle Texture;
    ERHIAccess Access = ERHIAccess::Unknown;
};

// Simple transient texture pool reusing non-overlapping textures by (W, H, Format, Usage)
class FRDGTexturePool
{
public:
    FRHITextureRef Acquire(const FRHITextureDesc& Desc);
    void Release(const FRHITextureRef& Texture);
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
        bool bInUse = false;
    };

    TArray<FPoolEntry> Entries;
    uint64 CurrentInUseBytes = 0;
    uint64 TransientPeakBytes = 0;
    uint32 ReusedCount = 0;
    uint32 CreatedCount = 0;
};

struct FRDGPassExecuteContext
{
    FRHICommandList& RHICmdList;
    std::function<FRHITextureRef(FRDGTextureHandle)> ResolveTextureFn;

    FRHITextureRef GetTexture(FRDGTextureHandle Handle) const
    {
        return ResolveTextureFn ? ResolveTextureFn(Handle) : nullptr;
    }
};

// Render Dependency Graph builder:
// - Automatic Dead-Pass Culling
// - Automatic ERHIAccess barrier insertion (vkCmdPipelineBarrier2)
// - Transient texture lifetime analysis & pool reuse
// - Optional per-pass GPU timestamp profiling
class FRDGBuilder
{
public:
    explicit FRDGBuilder(FRDGTexturePool* InExternalPool = nullptr, bool bInEnableTimestamps = true);

    FRDGTextureHandle CreateTexture(const FString& Name, const FRHITextureDesc& Desc);
    FRDGTextureHandle RegisterExternalTexture(const FString& Name, const FRHITextureRef& Texture, ERHIAccess InitialAccess);
    void QueueTextureExtraction(FRDGTextureHandle Handle, ERHIAccess FinalAccess);

    using FPassExecuteFunc = std::function<void(FRDGPassExecuteContext&)>;

    void AddPass(
        const FString& Name,
        const TArray<FRDGTextureUsage>& Reads,
        const TArray<FRDGTextureUsage>& Writes,
        FPassExecuteFunc ExecuteFn,
        bool bNeverCull = false);

    void Compile();
    void Execute(FRHICommandList& RHICmdList);

    FRHITextureRef ResolveTexture(FRDGTextureHandle Handle) const;
    uint32 GetCulledPassCount() const { return CulledPassCount; }
    uint32 GetExecutedPassCount() const { return ExecutedPassCount; }
    uint64 GetPeakTransientBytes() const { return ActivePool ? ActivePool->GetTransientPeakBytes() : 0; }
    bool WasPassCulled(const FString& PassName) const;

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
        bool bLive = false;
    };

    struct FPassRecord
    {
        FString Name;
        TArray<FRDGTextureUsage> Reads;
        TArray<FRDGTextureUsage> Writes;
        FPassExecuteFunc ExecuteFn;
        bool bNeverCull = false;
        bool bCulled = false;
        TArray<uint32> DependsOnPasses;
    };

    TArray<FTextureRecord> Textures;
    TArray<FPassRecord> Passes;
    TArray<FRHITextureRef> AcquiredThisFrame;
    FRDGTexturePool OwnedPool;
    FRDGTexturePool* ActivePool = nullptr;
    bool bEnableTimestamps = true;
    bool bCompiled = false;
    uint32 CulledPassCount = 0;
    uint32 ExecutedPassCount = 0;
};
