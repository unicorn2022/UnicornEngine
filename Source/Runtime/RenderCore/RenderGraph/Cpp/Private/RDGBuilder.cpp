#include "RDGBuilder.h"
#include "DynamicRHI.h"

#include <queue>

DEFINE_LOG_CATEGORY(LogRDG);

uint64 FRDGTexturePool::EstimateTextureBytes(const FRHITextureDesc& Desc)
{
    uint64 Bpp = 4;
    switch (Desc.Format)
    {
    case EPixelFormat::R8_UNORM:               Bpp = 1;  break;
    case EPixelFormat::R16G16_SFLOAT:
    case EPixelFormat::R32_SFLOAT:
    case EPixelFormat::R32_UINT:
    case EPixelFormat::D32_SFLOAT:
    case EPixelFormat::D24_UNORM_S8_UINT:
    case EPixelFormat::R8G8B8A8_UNORM:
    case EPixelFormat::R8G8B8A8_SRGB:
    case EPixelFormat::B8G8R8A8_UNORM:
    case EPixelFormat::B8G8R8A8_SRGB:          Bpp = 4;  break;
    case EPixelFormat::R32G32_SFLOAT:
    case EPixelFormat::R16G16B16A16_UNORM:
    case EPixelFormat::R16G16B16A16_SFLOAT:    Bpp = 8;  break;
    case EPixelFormat::R32G32B32A32_SFLOAT:    Bpp = 16; break;
    default:                                   Bpp = 8;  break;
    }

    uint64 SingleLayerBytes = 0;
    uint32 W = std::max(1u, Desc.Width);
    uint32 H = std::max(1u, Desc.Height);
    uint32 D = std::max(1u, Desc.Depth);
    const uint32 Mips = std::max(1u, Desc.MipLevels);
    for (uint32 m = 0; m < Mips; ++m)
    {
        const uint64 RowBytes = (static_cast<uint64>(W) * Bpp + 255ull) & ~255ull;
        SingleLayerBytes += RowBytes * static_cast<uint64>(H) * static_cast<uint64>(D);
        W = std::max(1u, W >> 1u);
        H = std::max(1u, H >> 1u);
        D = std::max(1u, D >> 1u);
    }
    return SingleLayerBytes * static_cast<uint64>(std::max(1u, Desc.ArrayLayers));
}

FRHITextureRef FRDGTexturePool::Acquire(const FRHITextureDesc& Desc, ERHIAccess* OutLastAccess)
{
    for (auto& E : Entries)
    {
        if (!E.bInUse && E.Texture)
        {
            const auto& ED = E.Texture->GetDesc();
            if (ED.Width == Desc.Width && ED.Height == Desc.Height && ED.Depth == Desc.Depth &&
                ED.ArrayLayers == Desc.ArrayLayers && ED.Format == Desc.Format && ED.Usage == Desc.Usage && ED.MipLevels == Desc.MipLevels)
            {
                E.bInUse = true;
                E.LastUsedFrame = CurrentFrame;
                CurrentInUseBytes += E.Bytes;
                TransientPeakBytes = std::max(TransientPeakBytes, CurrentInUseBytes);
                ++ReusedCount;
                if (OutLastAccess)
                {
                    *OutLastAccess = E.LastAccess;
                }
                return E.Texture;
            }
        }
    }

    if (OutLastAccess)
    {
        *OutLastAccess = ERHIAccess::Unknown;
    }

    if (!GDynamicRHI)
    {
        return nullptr;
    }

    FRHITextureRef NewTex = GDynamicRHI->CreateTexture2D(Desc);
    const uint64 Bytes = EstimateTextureBytes(Desc);
    Entries.push_back({ NewTex, Bytes, ERHIAccess::Unknown, CurrentFrame, true });
    CurrentInUseBytes += Bytes;
    TransientPeakBytes = std::max(TransientPeakBytes, CurrentInUseBytes);
    ++CreatedCount;
    return NewTex;
}

void FRDGTexturePool::Release(const FRHITextureRef& Texture, ERHIAccess CurrentAccess)
{
    if (!Texture)
    {
        return;
    }
    for (auto& E : Entries)
    {
        if (E.Texture == Texture && E.bInUse)
        {
            E.bInUse = false;
            E.LastAccess = CurrentAccess;
            E.LastUsedFrame = CurrentFrame;
            CurrentInUseBytes = (CurrentInUseBytes >= E.Bytes) ? (CurrentInUseBytes - E.Bytes) : 0;
            return;
        }
    }
}

void FRDGTexturePool::BeginFrame(uint64 FrameNumber)
{
    CurrentFrame = FrameNumber;
}

uint32 FRDGTexturePool::SweepExpired(uint64 MaxUnusedFrames)
{
    uint32 Removed = 0;
    Entries.erase(
        std::remove_if(Entries.begin(), Entries.end(), [&](const FPoolEntry& E)
        {
            if (!E.bInUse && CurrentFrame > E.LastUsedFrame + MaxUnusedFrames)
            {
                ++Removed;
                return true;
            }
            return false;
        }),
        Entries.end());
    AliasedEntries.erase(
        std::remove_if(AliasedEntries.begin(), AliasedEntries.end(), [&](const FAliasedTexEntry& TE)
        {
            if (CurrentFrame > TE.LastUsedFrame + MaxUnusedFrames)
            {
                ++Removed;
                return true;
            }
            return false;
        }),
        AliasedEntries.end());
    return Removed;
}

void FRDGTexturePool::ResetAll()
{
    Entries.clear();
    AliasedEntries.clear();
    AliasingHeaps.clear();
    CurrentInUseBytes = 0;
    TransientPeakBytes = 0;
    AliasedHeapPeakBytes = 0;
    ReusedCount = 0;
    CreatedCount = 0;
}

FRHIMemoryHeapRef FRDGTexturePool::AcquireAliasingHeap(uint32 MemoryTypeBits, uint64 MinSizeBytes, uint64 Alignment)
{
    if (!GDynamicRHI || MinSizeBytes == 0)
    {
        return nullptr;
    }

    for (auto& HE : AliasingHeaps)
    {
        if (HE.MemoryTypeBits == MemoryTypeBits)
        {
            if (HE.Heap && HE.Heap->GetSizeBytes() >= MinSizeBytes && HE.Heap->GetAlignment() >= Alignment)
            {
                return HE.Heap;
            }
            // Evict cached aliased images bound to the old smaller heap before replacing it
            const FRHIMemoryHeap* OldPtr = HE.Heap.get();
            AliasedEntries.erase(
                std::remove_if(AliasedEntries.begin(), AliasedEntries.end(),
                    [OldPtr](const FAliasedTexEntry& TE) { return TE.HeapPtr == OldPtr; }),
                AliasedEntries.end());

            // Grow with small headroom to avoid frequent reallocation
            const uint64 AllocBytes = std::max(MinSizeBytes, (HE.Heap ? (HE.Heap->GetSizeBytes() * 3u / 2u) : MinSizeBytes));
            HE.Heap = GDynamicRHI->CreateAliasingMemoryHeap(AllocBytes, Alignment, MemoryTypeBits, "RDG_AliasHeap");
            return HE.Heap;
        }
    }

    FRHIMemoryHeapRef NewHeap = GDynamicRHI->CreateAliasingMemoryHeap(MinSizeBytes, Alignment, MemoryTypeBits, "RDG_AliasHeap");
    if (NewHeap)
    {
        AliasingHeaps.push_back({ MemoryTypeBits, NewHeap });
    }
    return NewHeap;
}

FRHITextureRef FRDGTexturePool::AcquireAliasedTexture(const FRHIMemoryHeapRef& Heap, uint64 OffsetBytes, const FRHITextureDesc& Desc)
{
    if (!Heap || !GDynamicRHI)
    {
        return nullptr;
    }

    const FRHIMemoryHeap* HeapPtr = Heap.get();
    for (auto& TE : AliasedEntries)
    {
        if (TE.HeapPtr == HeapPtr &&
            TE.OffsetBytes == OffsetBytes &&
            TE.Desc.Width == Desc.Width &&
            TE.Desc.Height == Desc.Height &&
            TE.Desc.Format == Desc.Format &&
            TE.Desc.Usage == Desc.Usage &&
            TE.Desc.MipLevels == Desc.MipLevels &&
            TE.Desc.ArrayLayers == Desc.ArrayLayers)
        {
            TE.LastUsedFrame = CurrentFrame;
            ++ReusedCount;
            return TE.Texture;
        }
    }

    FRHITextureRef NewTex = GDynamicRHI->CreateAliasedTexture2D(Desc, Heap, OffsetBytes);
    if (NewTex)
    {
        AliasedEntries.push_back({ HeapPtr, OffsetBytes, Desc, NewTex, CurrentFrame });
        ++CreatedCount;
    }
    return NewTex;
}

// ============================================================================
// FRDGBufferPool
// ============================================================================
FRHIBufferRef FRDGBufferPool::Acquire(const FRHIBufferDesc& Desc, ERHIAccess* OutLastAccess)
{
    for (auto& E : Entries)
    {
        if (!E.bInUse && E.Buffer && E.Bytes == Desc.SizeBytes && E.Usage == Desc.Usage)
        {
            E.bInUse = true;
            E.LastUsedFrame = CurrentFrame;
            CurrentInUseBytes += E.Bytes;
            TransientPeakBytes = std::max(TransientPeakBytes, CurrentInUseBytes);
            if (OutLastAccess)
            {
                *OutLastAccess = E.LastAccess;
            }
            return E.Buffer;
        }
    }

    if (OutLastAccess)
    {
        *OutLastAccess = ERHIAccess::Unknown;
    }

    if (!GDynamicRHI)
    {
        return nullptr;
    }

    FRHIBufferRef NewBuf = GDynamicRHI->CreateBuffer(Desc);
    Entries.push_back({ NewBuf, Desc.SizeBytes, Desc.Usage, ERHIAccess::Unknown, CurrentFrame, true });
    CurrentInUseBytes += Desc.SizeBytes;
    TransientPeakBytes = std::max(TransientPeakBytes, CurrentInUseBytes);
    return NewBuf;
}

void FRDGBufferPool::Release(const FRHIBufferRef& Buffer, ERHIAccess CurrentAccess)
{
    if (!Buffer)
    {
        return;
    }
    for (auto& E : Entries)
    {
        if (E.Buffer == Buffer && E.bInUse)
        {
            E.bInUse = false;
            E.LastAccess = CurrentAccess;
            E.LastUsedFrame = CurrentFrame;
            CurrentInUseBytes = (CurrentInUseBytes >= E.Bytes) ? (CurrentInUseBytes - E.Bytes) : 0;
            return;
        }
    }
}

void FRDGBufferPool::BeginFrame(uint64 FrameNumber)
{
    CurrentFrame = FrameNumber;
}

uint32 FRDGBufferPool::SweepExpired(uint64 MaxUnusedFrames)
{
    uint32 Removed = 0;
    Entries.erase(
        std::remove_if(Entries.begin(), Entries.end(), [&](const FPoolEntry& E)
        {
            if (!E.bInUse && CurrentFrame > E.LastUsedFrame + MaxUnusedFrames)
            {
                ++Removed;
                return true;
            }
            return false;
        }),
        Entries.end());
    AliasedEntries.erase(
        std::remove_if(AliasedEntries.begin(), AliasedEntries.end(), [&](const FAliasedBufEntry& BE)
        {
            if (CurrentFrame > BE.LastUsedFrame + MaxUnusedFrames)
            {
                ++Removed;
                return true;
            }
            return false;
        }),
        AliasedEntries.end());
    return Removed;
}

void FRDGBufferPool::ResetAll()
{
    Entries.clear();
    AliasedEntries.clear();
    AliasingHeaps.clear();
    CurrentInUseBytes = 0;
    TransientPeakBytes = 0;
    AliasedHeapPeakBytes = 0;
}

FRHIMemoryHeapRef FRDGBufferPool::AcquireAliasingHeap(uint32 MemoryTypeBits, uint64 MinSizeBytes, uint64 Alignment)
{
    if (!GDynamicRHI || MinSizeBytes == 0)
    {
        return nullptr;
    }

    for (auto& HE : AliasingHeaps)
    {
        if (HE.MemoryTypeBits == MemoryTypeBits)
        {
            if (HE.Heap && HE.Heap->GetSizeBytes() >= MinSizeBytes && HE.Heap->GetAlignment() >= Alignment)
            {
                return HE.Heap;
            }
            const FRHIMemoryHeap* OldPtr = HE.Heap.get();
            AliasedEntries.erase(
                std::remove_if(AliasedEntries.begin(), AliasedEntries.end(),
                    [OldPtr](const FAliasedBufEntry& BE) { return BE.HeapPtr == OldPtr; }),
                AliasedEntries.end());
            const uint64 AllocBytes = std::max(MinSizeBytes, (HE.Heap ? (HE.Heap->GetSizeBytes() * 3u / 2u) : MinSizeBytes));
            HE.Heap = GDynamicRHI->CreateAliasingMemoryHeap(AllocBytes, Alignment, MemoryTypeBits, "RDG_BufAliasHeap");
            return HE.Heap;
        }
    }

    FRHIMemoryHeapRef NewHeap = GDynamicRHI->CreateAliasingMemoryHeap(MinSizeBytes, Alignment, MemoryTypeBits, "RDG_BufAliasHeap");
    if (NewHeap)
    {
        AliasingHeaps.push_back({ MemoryTypeBits, NewHeap });
    }
    return NewHeap;
}

FRHIBufferRef FRDGBufferPool::AcquireAliasedBuffer(const FRHIMemoryHeapRef& Heap, uint64 OffsetBytes, const FRHIBufferDesc& Desc)
{
    if (!Heap || !GDynamicRHI)
    {
        return nullptr;
    }

    const FRHIMemoryHeap* HeapPtr = Heap.get();
    for (auto& BE : AliasedEntries)
    {
        if (BE.HeapPtr == HeapPtr &&
            BE.OffsetBytes == OffsetBytes &&
            BE.Desc.SizeBytes == Desc.SizeBytes &&
            BE.Desc.Usage == Desc.Usage)
        {
            BE.LastUsedFrame = CurrentFrame;
            return BE.Buffer;
        }
    }

    FRHIBufferRef NewBuf = GDynamicRHI->CreateAliasedBuffer(Desc, Heap, OffsetBytes);
    if (NewBuf)
    {
        AliasedEntries.push_back({ HeapPtr, OffsetBytes, Desc, NewBuf, CurrentFrame });
    }
    return NewBuf;
}

// ============================================================================
// FRDGBuilder
// ============================================================================
bool FRDGBuilder::IsWriteAccess(ERHIAccess Access)
{
    return EnumHasAnyFlags(Access,
        ERHIAccess::RTV |
        ERHIAccess::DSVWrite |
        ERHIAccess::UAVGraphics |
        ERHIAccess::UAVCompute |
        ERHIAccess::CopyDst);
}

bool FRDGBuilder::NeedsBarrier(ERHIAccess Before, ERHIAccess After)
{
    // Always synchronize when state changes, or across consecutive write/UAV accesses (e.g. UAVCompute -> UAVCompute)
    return (Before != After) || IsWriteAccess(Before);
}

FRDGBuilder::FRDGBuilder(FRDGTexturePool* InExternalPool, bool bInEnableTimestamps, FRDGBufferPool* InExternalBufferPool)
    : ActivePool(InExternalPool ? InExternalPool : &OwnedPool)
    , ActiveBufferPool(InExternalBufferPool ? InExternalBufferPool : &OwnedBufferPool)
    , bEnableTimestamps(bInEnableTimestamps)
{
}

FRDGTextureHandle FRDGBuilder::CreateTexture(const FString& Name, const FRHITextureDesc& Desc)
{
    FTextureRecord Rec;
    Rec.Name = Name;
    Rec.Desc = Desc;
    Rec.Desc.DebugName = Name;
    Rec.bExternal = false;
    Rec.InitialAccess = ERHIAccess::Unknown;
    Rec.CurrentAccess = ERHIAccess::Unknown;

    const uint32 Idx = static_cast<uint32>(Textures.size());
    Textures.push_back(std::move(Rec));
    return FRDGTextureHandle{ Idx };
}

FRDGTextureHandle FRDGBuilder::RegisterExternalTexture(const FString& Name, const FRHITextureRef& Texture, ERHIAccess InitialAccess)
{
    FTextureRecord Rec;
    Rec.Name = Name;
    if (Texture)
    {
        Rec.Desc = Texture->GetDesc();
    }
    Rec.PhysicalTexture = Texture;
    Rec.bExternal = true;
    Rec.InitialAccess = InitialAccess;
    Rec.CurrentAccess = InitialAccess;

    const uint32 Idx = static_cast<uint32>(Textures.size());
    Textures.push_back(std::move(Rec));
    return FRDGTextureHandle{ Idx };
}

void FRDGBuilder::QueueTextureExtraction(FRDGTextureHandle Handle, ERHIAccess FinalAccess)
{
    check(Handle.Index < Textures.size());
    Textures[Handle.Index].bExtract = true;
    Textures[Handle.Index].ExtractFinalAccess = FinalAccess;
}

FRDGBufferHandle FRDGBuilder::CreateBuffer(const FString& Name, const FRHIBufferDesc& Desc)
{
    FBufferRecord Rec;
    Rec.Name = Name;
    Rec.Desc = Desc;
    Rec.Desc.DebugName = Name;
    Rec.bExternal = false;
    Rec.InitialAccess = ERHIAccess::Unknown;
    Rec.CurrentAccess = ERHIAccess::Unknown;

    const uint32 Idx = static_cast<uint32>(Buffers.size());
    Buffers.push_back(std::move(Rec));
    return FRDGBufferHandle{ Idx };
}

FRDGBufferHandle FRDGBuilder::RegisterExternalBuffer(const FString& Name, const FRHIBufferRef& Buffer, ERHIAccess InitialAccess)
{
    FBufferRecord Rec;
    Rec.Name = Name;
    if (Buffer)
    {
        Rec.Desc.SizeBytes = Buffer->GetSize();
        Rec.Desc.DebugName = Name;
    }
    Rec.PhysicalBuffer = Buffer;
    Rec.bExternal = true;
    Rec.InitialAccess = InitialAccess;
    Rec.CurrentAccess = InitialAccess;

    const uint32 Idx = static_cast<uint32>(Buffers.size());
    Buffers.push_back(std::move(Rec));
    return FRDGBufferHandle{ Idx };
}

void FRDGBuilder::QueueBufferExtraction(FRDGBufferHandle Handle, ERHIAccess FinalAccess)
{
    check(Handle.Index < Buffers.size());
    Buffers[Handle.Index].bExtract = true;
    Buffers[Handle.Index].ExtractFinalAccess = FinalAccess;
}

void FRDGBuilder::AddPass(
    const FString& Name,
    const TArray<FRDGTextureUsage>& Reads,
    const TArray<FRDGTextureUsage>& Writes,
    FPassExecuteFunc ExecuteFn,
    bool bNeverCull)
{
    AddPass(Name, Reads, Writes, {}, {}, std::move(ExecuteFn), bNeverCull);
}

void FRDGBuilder::AddPass(
    const FString& Name,
    const TArray<FRDGTextureUsage>& TexReads,
    const TArray<FRDGTextureUsage>& TexWrites,
    const TArray<FRDGBufferUsage>& BufReads,
    const TArray<FRDGBufferUsage>& BufWrites,
    FPassExecuteFunc ExecuteFn,
    bool bNeverCull)
{
    const uint32 PassIdx = static_cast<uint32>(Passes.size());
    FPassRecord Pass;
    Pass.Name = Name;
    Pass.StageId = CurrentStageId;
    Pass.Queue = CurrentQueueType;
    Pass.Reads = TexReads;
    Pass.Writes = TexWrites;
    Pass.BufferReads = BufReads;
    Pass.BufferWrites = BufWrites;
    Pass.ExecuteFn = std::move(ExecuteFn);
    Pass.bNeverCull = bNeverCull;

    auto AddDepUnique = [&](uint32 DepPass)
    {
        if (DepPass == PassIdx) return;
        if (std::find(Pass.DependsOnPasses.begin(), Pass.DependsOnPasses.end(), DepPass) == Pass.DependsOnPasses.end())
        {
            Pass.DependsOnPasses.push_back(DepPass);
        }
    };

    auto EnsureSubresourceTracking = [](FTextureRecord& T)
    {
        if (T.bHasSubresourceDeps) return;
        T.bHasSubresourceDeps = true;
        const uint32 Mips = std::max(1u, T.Desc.MipLevels);
        const uint32 Layers = std::max(1u, T.Desc.ArrayLayers);
        T.SubresourceDeps.reserve(static_cast<size_t>(Mips) * Layers);
        for (uint32 l = 0; l < Layers; ++l)
        {
            for (uint32 m = 0; m < Mips; ++m)
            {
                FSubresourceDepTrack Track;
                Track.Key = { m, l };
                Track.LastWriterPass = T.LastWriterPass;
                Track.LastReaderPasses = T.LastReaderPasses;
                T.SubresourceDeps.push_back(std::move(Track));
            }
        }
    };

    auto ForEachSubresourceDep = [&](FTextureRecord& T, const FRDGTextureSubresourceRange& Range, auto&& Fn)
    {
        const uint32 TotalMips = std::max(1u, T.Desc.MipLevels);
        const uint32 TotalLayers = std::max(1u, T.Desc.ArrayLayers);
        const uint32 BaseMip = std::min(Range.BaseMipLevel, TotalMips - 1u);
        const uint32 MipCount = (Range.MipLevelCount == UINT32_MAX)
            ? (TotalMips - BaseMip)
            : std::min(Range.MipLevelCount, TotalMips - BaseMip);
        const uint32 BaseLayer = std::min(Range.BaseArrayLayer, TotalLayers - 1u);
        const uint32 LayerCount = (Range.ArrayLayerCount == UINT32_MAX)
            ? (TotalLayers - BaseLayer)
            : std::min(Range.ArrayLayerCount, TotalLayers - BaseLayer);

        for (uint32 l = 0; l < LayerCount; ++l)
        {
            for (uint32 m = 0; m < MipCount; ++m)
            {
                const FSubresourceKey Key{ BaseMip + m, BaseLayer + l };
                FSubresourceDepTrack* Found = nullptr;
                for (auto& Entry : T.SubresourceDeps)
                {
                    if (Entry.Key == Key) { Found = &Entry; break; }
                }
                if (!Found)
                {
                    T.SubresourceDeps.push_back({ Key, -1, {} });
                    Found = &T.SubresourceDeps.back();
                }
                Fn(*Found);
            }
        }
    };

    // Promote textures with explicit subresource ranges into per-subresource hazard tracking
    for (const auto& R : TexReads)
    {
        if (R.Texture.IsValid() && !R.SubresourceRange.IsWholeResource())
        {
            EnsureSubresourceTracking(Textures[R.Texture.Index]);
        }
    }
    for (const auto& W : TexWrites)
    {
        if (W.Texture.IsValid() && !W.SubresourceRange.IsWholeResource())
        {
            EnsureSubresourceTracking(Textures[W.Texture.Index]);
        }
    }

    // Texture dependencies: subresource-accurate RAW, WAW, WAR
    for (const auto& R : TexReads)
    {
        if (!R.Texture.IsValid()) continue;
        auto& T = Textures[R.Texture.Index];
        if (T.bHasSubresourceDeps)
        {
            ForEachSubresourceDep(T, R.SubresourceRange, [&](FSubresourceDepTrack& S) {
                if (S.LastWriterPass >= 0) AddDepUnique(static_cast<uint32>(S.LastWriterPass));
            });
        }
        else if (T.LastWriterPass >= 0)
        {
            AddDepUnique(static_cast<uint32>(T.LastWriterPass));
        }
    }
    for (const auto& W : TexWrites)
    {
        if (!W.Texture.IsValid()) continue;
        auto& T = Textures[W.Texture.Index];
        if (T.bHasSubresourceDeps)
        {
            ForEachSubresourceDep(T, W.SubresourceRange, [&](FSubresourceDepTrack& S) {
                if (S.LastWriterPass >= 0) AddDepUnique(static_cast<uint32>(S.LastWriterPass));
                for (uint32 Reader : S.LastReaderPasses) AddDepUnique(Reader);
            });
        }
        else
        {
            if (T.LastWriterPass >= 0) AddDepUnique(static_cast<uint32>(T.LastWriterPass));
            for (uint32 Reader : T.LastReaderPasses) AddDepUnique(Reader);
        }
    }

    // Buffer dependencies: RAW, WAW, WAR
    for (const auto& R : BufReads)
    {
        if (!R.Buffer.IsValid()) continue;
        auto& B = Buffers[R.Buffer.Index];
        if (B.LastWriterPass >= 0) AddDepUnique(static_cast<uint32>(B.LastWriterPass));
    }
    for (const auto& W : BufWrites)
    {
        if (!W.Buffer.IsValid()) continue;
        auto& B = Buffers[W.Buffer.Index];
        if (B.LastWriterPass >= 0) AddDepUnique(static_cast<uint32>(B.LastWriterPass));
        for (uint32 Reader : B.LastReaderPasses) AddDepUnique(Reader);
    }

    // Update tracking lists after adding all edges for this pass
    for (const auto& R : TexReads)
    {
        if (!R.Texture.IsValid()) continue;
        auto& T = Textures[R.Texture.Index];
        if (T.bHasSubresourceDeps)
        {
            ForEachSubresourceDep(T, R.SubresourceRange, [&](FSubresourceDepTrack& S) {
                if (std::find(S.LastReaderPasses.begin(), S.LastReaderPasses.end(), PassIdx) == S.LastReaderPasses.end())
                {
                    S.LastReaderPasses.push_back(PassIdx);
                }
            });
        }
        else if (std::find(T.LastReaderPasses.begin(), T.LastReaderPasses.end(), PassIdx) == T.LastReaderPasses.end())
        {
            T.LastReaderPasses.push_back(PassIdx);
        }
    }
    for (const auto& W : TexWrites)
    {
        if (!W.Texture.IsValid()) continue;
        auto& T = Textures[W.Texture.Index];
        if (T.bHasSubresourceDeps)
        {
            ForEachSubresourceDep(T, W.SubresourceRange, [&](FSubresourceDepTrack& S) {
                S.LastWriterPass = static_cast<int32>(PassIdx);
                S.LastReaderPasses.clear();
            });
        }
        else
        {
            T.LastWriterPass = static_cast<int32>(PassIdx);
            T.LastReaderPasses.clear();
        }
    }
    for (const auto& R : BufReads)
    {
        if (!R.Buffer.IsValid()) continue;
        auto& B = Buffers[R.Buffer.Index];
        if (std::find(B.LastReaderPasses.begin(), B.LastReaderPasses.end(), PassIdx) == B.LastReaderPasses.end())
        {
            B.LastReaderPasses.push_back(PassIdx);
        }
    }
    for (const auto& W : BufWrites)
    {
        if (!W.Buffer.IsValid()) continue;
        auto& B = Buffers[W.Buffer.Index];
        B.LastWriterPass = static_cast<int32>(PassIdx);
        B.LastReaderPasses.clear();
    }

    Passes.push_back(std::move(Pass));
}

void FRDGBuilder::Compile()
{
    if (bCompiled)
    {
        return;
    }

    // 1. Dead-Pass Culling: mark roots (passes writing extracted textures/buffers or marked bNeverCull)
    TArray<bool> PassLive(Passes.size(), false);
    TArray<uint32> Stack;

    for (uint32 i = 0; i < Passes.size(); ++i)
    {
        bool bIsRoot = Passes[i].bNeverCull;
        if (!bIsRoot)
        {
            for (const auto& W : Passes[i].Writes)
            {
                if (W.Texture.IsValid() && Textures[W.Texture.Index].bExtract)
                {
                    bIsRoot = true;
                    break;
                }
            }
        }
        if (!bIsRoot)
        {
            for (const auto& W : Passes[i].BufferWrites)
            {
                if (W.Buffer.IsValid() && Buffers[W.Buffer.Index].bExtract)
                {
                    bIsRoot = true;
                    break;
                }
            }
        }
        if (bIsRoot && !PassLive[i])
        {
            PassLive[i] = true;
            Stack.push_back(i);
        }
    }

    while (!Stack.empty())
    {
        const uint32 Curr = Stack.back();
        Stack.pop_back();
        for (uint32 Dep : Passes[Curr].DependsOnPasses)
        {
            if (Dep < Passes.size() && !PassLive[Dep])
            {
                PassLive[Dep] = true;
                Stack.push_back(Dep);
            }
        }
    }

    CulledPassCount = 0;
    for (uint32 i = 0; i < Passes.size(); ++i)
    {
        Passes[i].bCulled = !PassLive[i];
        if (Passes[i].bCulled)
        {
            ++CulledPassCount;
        }
    }

    // Deterministic Kahn topological sort over live passes (min-heap keyed by original PassIndex)
    const uint32 NumPasses = static_cast<uint32>(Passes.size());
    TArray<uint32> InDegree(NumPasses, 0);
    TArray<TArray<uint32>> Adj(NumPasses);
    for (uint32 i = 0; i < NumPasses; ++i)
    {
        if (Passes[i].bCulled) continue;
        for (uint32 Dep : Passes[i].DependsOnPasses)
        {
            if (Dep < NumPasses && !Passes[Dep].bCulled && Dep != i)
            {
                Adj[Dep].push_back(i);
                ++InDegree[i];
            }
        }
    }

    std::priority_queue<uint32, std::vector<uint32>, std::greater<uint32>> Ready;
    for (uint32 i = 0; i < NumPasses; ++i)
    {
        if (!Passes[i].bCulled && InDegree[i] == 0)
        {
            Ready.push(i);
        }
    }

    ExecutionOrder.clear();
    ExecutionOrder.reserve(NumPasses - CulledPassCount);
    while (!Ready.empty())
    {
        const uint32 U = Ready.top();
        Ready.pop();
        ExecutionOrder.push_back(U);
        for (uint32 V : Adj[U])
        {
            if (--InDegree[V] == 0)
            {
                Ready.push(V);
            }
        }
    }
    // Report explicit error if a dependency cycle exists among live passes
    bHasDependencyCycle = false;
    if (ExecutionOrder.size() < NumPasses - CulledPassCount)
    {
        bHasDependencyCycle = true;
        FString CyclicNames;
        for (uint32 i = 0; i < NumPasses; ++i)
        {
            if (!Passes[i].bCulled &&
                std::find(ExecutionOrder.begin(), ExecutionOrder.end(), i) == ExecutionOrder.end())
            {
                if (!CyclicNames.empty()) CyclicNames += ", ";
                CyclicNames += Passes[i].Name;
                ExecutionOrder.push_back(i);
            }
        }
        UNICORN_LOG(LogRDG, Error, "FRDGBuilder::Compile 检测到活跃 Pass 依赖环路: [%s]", CyclicNames.c_str());
    }

    // Plan automatic Split Barriers (same-queue distance >= 2) and Graphics <-> AsyncCompute Timeline Fork/Join
    CompiledSplitBarrierCount = 0;
    CompiledCrossQueueSyncCount = 0;
    {
        TArray<int32> PassExecRank(Passes.size(), -1);
        for (uint32 r = 0; r < ExecutionOrder.size(); ++r)
        {
            PassExecRank[ExecutionOrder[r]] = static_cast<int32>(r);
        }
        uint64 NextQueueTimeline = 1;
        for (uint32 r = 0; r < ExecutionOrder.size(); ++r)
        {
            const uint32 ConsumerIdx = ExecutionOrder[r];
            auto& Consumer = Passes[ConsumerIdx];
            if (Consumer.bCulled) continue;
            for (uint32 ProdIdx : Consumer.DependsOnPasses)
            {
                if (ProdIdx >= Passes.size() || Passes[ProdIdx].bCulled) continue;
                auto& Producer = Passes[ProdIdx];
                if (Producer.Queue != Consumer.Queue)
                {
                    if (Producer.SignalOwnQueueTimeline == 0)
                    {
                        Producer.SignalOwnQueueTimeline = NextQueueTimeline++;
                    }
                    if (Producer.SignalOwnQueueTimeline > Consumer.WaitOtherQueueTimeline)
                    {
                        Consumer.WaitOtherQueueTimeline = Producer.SignalOwnQueueTimeline;
                        Consumer.WaitSourceQueue = Producer.Queue;
                    }
                    ++CompiledCrossQueueSyncCount;
                }
                else if (PassExecRank[ProdIdx] >= 0 && (static_cast<int32>(r) - PassExecRank[ProdIdx]) >= 2)
                {
                    ++Producer.SplitProducerCount;
                    ++CompiledSplitBarrierCount;
                }
            }
        }
    }

    // Reset lifetimes and compute [FirstPass, LastPass] in topological execution index space
    for (auto& T : Textures) { T.bLive = false; T.FirstPass = INT32_MAX; T.LastPass = -1; T.bUseSubresourceStates = false; T.SubresourceStates.clear(); }
    for (auto& B : Buffers)  { B.bLive = false; B.FirstPass = INT32_MAX; B.LastPass = -1; }

    for (uint32 OrderIdx = 0; OrderIdx < ExecutionOrder.size(); ++OrderIdx)
    {
        const uint32 i = ExecutionOrder[OrderIdx];
        for (const auto& R : Passes[i].Reads)
        {
            if (!R.Texture.IsValid()) continue;
            auto& T = Textures[R.Texture.Index];
            T.bLive = true;
            T.FirstPass = std::min(T.FirstPass, static_cast<int32>(OrderIdx));
            T.LastPass = std::max(T.LastPass, static_cast<int32>(OrderIdx));
            if (!R.SubresourceRange.IsWholeResource()) T.bUseSubresourceStates = true;
        }
        for (const auto& W : Passes[i].Writes)
        {
            if (!W.Texture.IsValid()) continue;
            auto& T = Textures[W.Texture.Index];
            T.bLive = true;
            T.FirstPass = std::min(T.FirstPass, static_cast<int32>(OrderIdx));
            T.LastPass = std::max(T.LastPass, static_cast<int32>(OrderIdx));
            if (!W.SubresourceRange.IsWholeResource()) T.bUseSubresourceStates = true;
        }
        for (const auto& R : Passes[i].BufferReads)
        {
            if (!R.Buffer.IsValid()) continue;
            auto& B = Buffers[R.Buffer.Index];
            B.bLive = true;
            B.FirstPass = std::min(B.FirstPass, static_cast<int32>(OrderIdx));
            B.LastPass = std::max(B.LastPass, static_cast<int32>(OrderIdx));
        }
        for (const auto& W : Passes[i].BufferWrites)
        {
            if (!W.Buffer.IsValid()) continue;
            auto& B = Buffers[W.Buffer.Index];
            B.bLive = true;
            B.FirstPass = std::min(B.FirstPass, static_cast<int32>(OrderIdx));
            B.LastPass = std::max(B.LastPass, static_cast<int32>(OrderIdx));
        }
    }

    // Logical physical-memory aliasing strip-packing (deferring GPU heap/resource creation to Execute())
    AliasedSavedBytes = 0;
    CompiledTexAliasBuckets.clear();
    CompiledBufAliasBuckets.clear();
    CompiledTexAliasedPeakBytes = 0;
    CompiledBufAliasedPeakBytes = 0;
    if (bEnableAliasing)
    {
        auto AlignUp = [](uint64 Val, uint64 Align) -> uint64
        {
            if (Align <= 1) return Val;
            return ((Val + Align - 1) / Align) * Align;
        };

        struct FTransientItem
        {
            uint32 TexIdx = 0;
            uint64 Size = 0;
            uint64 Alignment = 65536;
            uint32 MemoryTypeBits = 0xFFFFFFFFu;
            int32 First = 0;
            int32 Last = 0;
        };

        struct FPlacedItem
        {
            uint64 Begin = 0;
            uint64 End = 0;
            int32 Last = 0;
            ERHIAccess FinalAccess = ERHIAccess::Unknown;
        };

        TArray<FTransientItem> Items;
        uint64 TotalUnaliased = 0;

        for (uint32 TexIdx = 0; TexIdx < static_cast<uint32>(Textures.size()); ++TexIdx)
        {
            auto& T = Textures[TexIdx];
            if (!T.bLive || T.bExternal || T.bExtract || T.LastPass < T.FirstPass)
            {
                continue;
            }
            uint64 Size = 0;
            uint64 Alignment = 65536;
            uint32 MemTypeBits = 0xFFFFFFFFu;
            if (!GDynamicRHI || !GDynamicRHI->GetTextureMemoryRequirements(T.Desc, Size, Alignment, MemTypeBits))
            {
                Size = FRDGTexturePool::EstimateTextureBytes(T.Desc);
                Alignment = 65536;
                MemTypeBits = 0xFFFFFFFFu;
            }
            TotalUnaliased += Size;
            Items.push_back({ TexIdx, Size, std::max<uint64>(Alignment, 65536ull), MemTypeBits, T.FirstPass, T.LastPass });
        }

        // Partition by MemoryTypeBits for valid aliasing within each physical heap
        struct FBucket
        {
            uint32 MemTypeBits = 0;
            uint64 MaxAlignment = 65536;
            uint64 PeakBytes = 0;
            TArray<FTransientItem> Items;
        };
        TArray<FBucket> Buckets;
        for (const auto& It : Items)
        {
            FBucket* Found = nullptr;
            for (auto& B : Buckets)
            {
                if (B.MemTypeBits == It.MemoryTypeBits) { Found = &B; break; }
            }
            if (!Found)
            {
                Buckets.push_back({ It.MemoryTypeBits, It.Alignment, 0, {} });
                Found = &Buckets.back();
            }
            Found->MaxAlignment = std::max(Found->MaxAlignment, It.Alignment);
            Found->Items.push_back(It);
        }

        uint64 TotalAliased = 0;
        for (auto& B : Buckets)
        {
            std::sort(B.Items.begin(), B.Items.end(), [](const FTransientItem& A, const FTransientItem& C)
            {
                return (A.First != C.First) ? (A.First < C.First) : (A.Size > C.Size);
            });

            TArray<FPlacedItem> Placed;
            uint64 BucketPeak = 0;
            TArray<uint64> Offsets(B.Items.size(), 0);
            TArray<ERHIAccess> PrevAccesses(B.Items.size(), ERHIAccess::Unknown);

            auto GetTexFinalAccess = [&](uint32 TexIdx) -> ERHIAccess
            {
                for (int32 oi = static_cast<int32>(ExecutionOrder.size()) - 1; oi >= 0; --oi)
                {
                    const auto& P = Passes[ExecutionOrder[static_cast<size_t>(oi)]];
                    for (const auto& W : P.Writes) { if (W.Texture.Index == TexIdx) return W.Access; }
                    for (const auto& R : P.Reads)  { if (R.Texture.Index == TexIdx) return R.Access; }
                }
                return ERHIAccess::Unknown;
            };

            for (size_t k = 0; k < B.Items.size(); ++k)
            {
                const auto& Iv = B.Items[k];
                uint64 Candidate = 0;
                for (;;)
                {
                    Candidate = AlignUp(Candidate, Iv.Alignment);
                    uint64 NextCandidate = 0;
                    bool bOverlap = false;
                    for (const auto& P : Placed)
                    {
                        if (P.Last < Iv.First) continue; // Lifetime already ended
                        if (Candidate < P.End && Candidate + Iv.Size > P.Begin)
                        {
                            bOverlap = true;
                            NextCandidate = std::max(NextCandidate, P.End);
                        }
                    }
                    if (!bOverlap) break;
                    Candidate = NextCandidate;
                }
                // Bitwise-OR preceding accesses across ALL evicted overlapping ranges
                ERHIAccess EvictedAccess = ERHIAccess::Unknown;
                for (const auto& P : Placed)
                {
                    if (P.Last < Iv.First && Candidate < P.End && Candidate + Iv.Size > P.Begin && P.FinalAccess != ERHIAccess::Unknown)
                    {
                        EvictedAccess = EvictedAccess | P.FinalAccess;
                    }
                }
                Offsets[k] = Candidate;
                PrevAccesses[k] = EvictedAccess;
                Placed.push_back({ Candidate, Candidate + Iv.Size, Iv.Last, GetTexFinalAccess(Iv.TexIdx) });
                BucketPeak = std::max(BucketPeak, Candidate + Iv.Size);
            }

            B.PeakBytes = AlignUp(BucketPeak, B.MaxAlignment);
            TotalAliased += B.PeakBytes;

            if (B.PeakBytes > 0 && !B.Items.empty())
            {
                FCompiledTexAliasBucket Plan;
                Plan.MemTypeBits = B.MemTypeBits;
                Plan.MaxAlignment = B.MaxAlignment;
                Plan.PeakBytes = B.PeakBytes;
                Plan.Items.reserve(B.Items.size());
                for (size_t k = 0; k < B.Items.size(); ++k)
                {
                    Plan.Items.push_back({ B.Items[k].TexIdx, Offsets[k], PrevAccesses[k] });
                }
                CompiledTexAliasBuckets.push_back(std::move(Plan));
            }
        }
        CompiledTexAliasedPeakBytes = TotalAliased;
        if (TotalUnaliased > TotalAliased)
        {
            AliasedSavedBytes += (TotalUnaliased - TotalAliased);
        }

        // M36-2 (RDG-02): Transient FRDGBuffer aligned strip-packing physical memory aliasing
        struct FTransientBufItem
        {
            uint32 BufIdx = 0;
            uint64 Size = 0;
            uint64 Alignment = 256;
            uint32 MemoryTypeBits = 0xFFFFFFFFu;
            int32 First = 0;
            int32 Last = 0;
        };
        struct FBufBucket
        {
            uint32 MemTypeBits = 0;
            uint64 MaxAlignment = 65536;
            uint64 PeakBytes = 0;
            TArray<FTransientBufItem> Items;
        };

        TArray<FTransientBufItem> BufItems;
        uint64 TotalBufUnaliased = 0;
        for (uint32 BufIdx = 0; BufIdx < static_cast<uint32>(Buffers.size()); ++BufIdx)
        {
            auto& B = Buffers[BufIdx];
            if (!B.bLive || B.bExternal || B.bExtract || B.LastPass < B.FirstPass || B.Desc.SizeBytes == 0)
            {
                continue;
            }
            if (EnumHasAnyFlags(B.Desc.Usage, EBufferUsageFlags::CpuVisible))
            {
                continue;
            }
            uint64 Size = 0;
            uint64 Alignment = 256;
            uint32 MemTypeBits = 0xFFFFFFFFu;
            if (!GDynamicRHI || !GDynamicRHI->GetBufferMemoryRequirements(B.Desc, Size, Alignment, MemTypeBits))
            {
                Size = B.Desc.SizeBytes;
                Alignment = 256;
                MemTypeBits = 0xFFFFFFFFu;
            }
            TotalBufUnaliased += Size;
            BufItems.push_back({ BufIdx, Size, std::max<uint64>(Alignment, 256ull), MemTypeBits, B.FirstPass, B.LastPass });
        }

        TArray<FBufBucket> BufBuckets;
        for (const auto& It : BufItems)
        {
            FBufBucket* Found = nullptr;
            for (auto& BB : BufBuckets)
            {
                if (BB.MemTypeBits == It.MemoryTypeBits) { Found = &BB; break; }
            }
            if (!Found)
            {
                BufBuckets.push_back({ It.MemoryTypeBits, std::max<uint64>(It.Alignment, 65536ull), 0, {} });
                Found = &BufBuckets.back();
            }
            Found->MaxAlignment = std::max(Found->MaxAlignment, It.Alignment);
            Found->Items.push_back(It);
        }

        uint64 TotalBufAliased = 0;
        for (auto& BB : BufBuckets)
        {
            std::sort(BB.Items.begin(), BB.Items.end(), [](const FTransientBufItem& A, const FTransientBufItem& C)
            {
                return (A.First != C.First) ? (A.First < C.First) : (A.Size > C.Size);
            });

            TArray<FPlacedItem> Placed;
            uint64 BucketPeak = 0;
            TArray<uint64> Offsets(BB.Items.size(), 0);
            TArray<ERHIAccess> PrevAccesses(BB.Items.size(), ERHIAccess::Unknown);

            auto GetBufFinalAccess = [&](uint32 BufIdx) -> ERHIAccess
            {
                for (int32 oi = static_cast<int32>(ExecutionOrder.size()) - 1; oi >= 0; --oi)
                {
                    const auto& P = Passes[ExecutionOrder[static_cast<size_t>(oi)]];
                    ERHIAccess Combined = ERHIAccess::Unknown;
                    for (const auto& W : P.BufferWrites) { if (W.Buffer.Index == BufIdx) Combined = Combined | W.Access; }
                    for (const auto& R : P.BufferReads)  { if (R.Buffer.Index == BufIdx) Combined = Combined | R.Access; }
                    if (Combined != ERHIAccess::Unknown) return Combined;
                }
                return ERHIAccess::Unknown;
            };

            for (size_t k = 0; k < BB.Items.size(); ++k)
            {
                const auto& Iv = BB.Items[k];
                uint64 Candidate = 0;
                for (;;)
                {
                    Candidate = AlignUp(Candidate, Iv.Alignment);
                    uint64 NextCandidate = 0;
                    bool bOverlap = false;
                    for (const auto& P : Placed)
                    {
                        if (P.Last < Iv.First) continue;
                        if (Candidate < P.End && Candidate + Iv.Size > P.Begin)
                        {
                            bOverlap = true;
                            NextCandidate = std::max(NextCandidate, P.End);
                        }
                    }
                    if (!bOverlap) break;
                    Candidate = NextCandidate;
                }
                ERHIAccess EvictedAccess = ERHIAccess::Unknown;
                for (const auto& P : Placed)
                {
                    if (P.Last < Iv.First && Candidate < P.End && Candidate + Iv.Size > P.Begin && P.FinalAccess != ERHIAccess::Unknown)
                    {
                        EvictedAccess = EvictedAccess | P.FinalAccess;
                    }
                }
                Offsets[k] = Candidate;
                PrevAccesses[k] = EvictedAccess;
                Placed.push_back({ Candidate, Candidate + Iv.Size, Iv.Last, GetBufFinalAccess(Iv.BufIdx) });
                BucketPeak = std::max(BucketPeak, Candidate + Iv.Size);
            }
            BB.PeakBytes = AlignUp(BucketPeak, BB.MaxAlignment);
            TotalBufAliased += BB.PeakBytes;

            if (BB.PeakBytes > 0 && !BB.Items.empty())
            {
                FCompiledBufAliasBucket Plan;
                Plan.MemTypeBits = BB.MemTypeBits;
                Plan.MaxAlignment = BB.MaxAlignment;
                Plan.PeakBytes = BB.PeakBytes;
                Plan.Items.reserve(BB.Items.size());
                for (size_t k = 0; k < BB.Items.size(); ++k)
                {
                    Plan.Items.push_back({ BB.Items[k].BufIdx, Offsets[k], PrevAccesses[k] });
                }
                CompiledBufAliasBuckets.push_back(std::move(Plan));
            }
        }
        CompiledBufAliasedPeakBytes = TotalBufAliased;
        if (TotalBufUnaliased > TotalBufAliased)
        {
            AliasedSavedBytes += (TotalBufUnaliased - TotalBufAliased);
        }
    }

    bCompiled = true;
}

void FRDGBuilder::Execute(FRHICommandList& RHICmdList)
{
    if (!bCompiled)
    {
        Compile();
    }

    ExecutedPassCount = 0;
    EmittedBarrierCount = 0;
    AcquiredThisFrame.clear();
    ExecutedReport = FRDGExecutedFrameReport{};
    ExecutedReport.CulledPassCount = CulledPassCount;
    ExecutedReport.AliasedSavedBytes = AliasedSavedBytes;
    TMap<FString, uint32> PassNameCounts;

    // Materialize physical VMA aliasing heaps and aliased resources strictly at Execute() time
    if (bEnableAliasing && GDynamicRHI)
    {
        if (ActivePool && !CompiledTexAliasBuckets.empty())
        {
            for (const auto& Plan : CompiledTexAliasBuckets)
            {
                FRHIMemoryHeapRef Heap = ActivePool->AcquireAliasingHeap(Plan.MemTypeBits, Plan.PeakBytes, Plan.MaxAlignment);
                if (!Heap) continue;
                for (const auto& Item : Plan.Items)
                {
                    auto& T = Textures[Item.TexIdx];
                    if (T.PhysicalTexture) continue;
                    FRHITextureRef AliasedTex = ActivePool->AcquireAliasedTexture(Heap, Item.OffsetBytes, T.Desc);
                    if (AliasedTex)
                    {
                        T.PhysicalTexture = AliasedTex;
                        T.bAliased = true;
                        T.bPendingAliasingBarrier = true;
                        T.AliasPrevAccess = Item.PrevAccess;
                        T.AliasOffsetBytes = Item.OffsetBytes;
                        T.CurrentAccess = ERHIAccess::Unknown;
                    }
                }
            }
            if (CompiledTexAliasedPeakBytes > 0)
            {
                ActivePool->SetAliasedHeapPeakBytes(CompiledTexAliasedPeakBytes);
            }
        }
        if (ActiveBufferPool && !CompiledBufAliasBuckets.empty())
        {
            for (const auto& Plan : CompiledBufAliasBuckets)
            {
                FRHIMemoryHeapRef Heap = ActiveBufferPool->AcquireAliasingHeap(Plan.MemTypeBits, Plan.PeakBytes, Plan.MaxAlignment);
                if (!Heap) continue;
                for (const auto& Item : Plan.Items)
                {
                    auto& B = Buffers[Item.BufIdx];
                    if (B.PhysicalBuffer) continue;
                    FRHIBufferRef AliasedBuf = ActiveBufferPool->AcquireAliasedBuffer(Heap, Item.OffsetBytes, B.Desc);
                    if (AliasedBuf)
                    {
                        B.PhysicalBuffer = AliasedBuf;
                        B.bAliased = true;
                        B.bPendingAliasingBarrier = true;
                        B.AliasPrevAccess = Item.PrevAccess;
                        B.AliasOffsetBytes = Item.OffsetBytes;
                        B.CurrentAccess = ERHIAccess::Unknown;
                    }
                }
            }
            if (CompiledBufAliasedPeakBytes > 0)
            {
                ActiveBufferPool->SetAliasedHeapPeakBytes(CompiledBufAliasedPeakBytes);
            }
        }
    }

    // O(T + B) pre-bucket transient births by OrderIdx (eliminates O(P*(T+B)) inner loops!)
    TArray<TArray<uint32>> TexBirthsByOrder(ExecutionOrder.size());
    TArray<TArray<uint32>> BufBirthsByOrder(ExecutionOrder.size());
    for (uint32 t = 0; t < Textures.size(); ++t)
    {
        const auto& Tex = Textures[t];
        if (Tex.bLive && !Tex.bExternal && !Tex.PhysicalTexture &&
            Tex.FirstPass >= 0 && static_cast<size_t>(Tex.FirstPass) < TexBirthsByOrder.size())
        {
            TexBirthsByOrder[static_cast<size_t>(Tex.FirstPass)].push_back(t);
        }
    }
    for (uint32 b = 0; b < Buffers.size(); ++b)
    {
        const auto& Buf = Buffers[b];
        if (Buf.bLive && !Buf.bExternal && !Buf.PhysicalBuffer &&
            Buf.FirstPass >= 0 && static_cast<size_t>(Buf.FirstPass) < BufBirthsByOrder.size())
        {
            BufBirthsByOrder[static_cast<size_t>(Buf.FirstPass)].push_back(b);
        }
    }

    for (uint32 OrderIdx = 0; OrderIdx < ExecutionOrder.size(); ++OrderIdx)
    {
        const uint32 i = ExecutionOrder[OrderIdx];
        auto& Pass = Passes[i];
        if (Pass.bCulled)
        {
            continue;
        }

        if (Pass.WaitOtherQueueTimeline > 0)
        {
            RHICmdList.EnqueueQueueWait(Pass.Queue, Pass.WaitSourceQueue, Pass.WaitOtherQueueTimeline);
        }

        for (uint32 t : TexBirthsByOrder[OrderIdx])
        {
            auto& Tex = Textures[t];
            if (!Tex.PhysicalTexture)
            {
                ERHIAccess PoolLastAccess = ERHIAccess::Unknown;
                Tex.PhysicalTexture = ActivePool->Acquire(Tex.Desc, &PoolLastAccess);
                Tex.CurrentAccess = PoolLastAccess;
                if (Tex.PhysicalTexture)
                {
                    AcquiredThisFrame.push_back(Tex.PhysicalTexture);
                }
            }
        }
        for (uint32 b : BufBirthsByOrder[OrderIdx])
        {
            auto& Buf = Buffers[b];
            if (!Buf.PhysicalBuffer)
            {
                ERHIAccess PoolLastAccess = ERHIAccess::Unknown;
                Buf.PhysicalBuffer = ActiveBufferPool->Acquire(Buf.Desc, &PoolLastAccess);
                Buf.CurrentAccess = PoolLastAccess;
            }
        }

        // Batch ALL texture & buffer barriers for this pass into a single vkCmdPipelineBarrier2
        FRHIBarrierBatch Batch;
        TArray<uint32> SeenTex;
        TArray<uint32> SeenBuf;

        auto QueueTexTransition = [&](const FRDGTextureUsage& U)
        {
            if (!U.Texture.IsValid()) return;
            auto& Tex = Textures[U.Texture.Index];
            if (!Tex.PhysicalTexture) return;

            if (!U.SubresourceRange.IsWholeResource() || Tex.bUseSubresourceStates)
            {
                const uint32 MipCount = (U.SubresourceRange.MipLevelCount == UINT32_MAX)
                    ? ((Tex.Desc.MipLevels > U.SubresourceRange.BaseMipLevel) ? (Tex.Desc.MipLevels - U.SubresourceRange.BaseMipLevel) : 1u)
                    : U.SubresourceRange.MipLevelCount;
                const uint32 TotalLayers = std::max(1u, Tex.Desc.ArrayLayers);
                const uint32 LayerCount = (U.SubresourceRange.ArrayLayerCount == UINT32_MAX)
                    ? ((TotalLayers > U.SubresourceRange.BaseArrayLayer) ? (TotalLayers - U.SubresourceRange.BaseArrayLayer) : 1u)
                    : U.SubresourceRange.ArrayLayerCount;

                const bool bAliasing = Tex.bPendingAliasingBarrier;
                for (uint32 l = 0; l < LayerCount; ++l)
                {
                    for (uint32 m = 0; m < MipCount; ++m)
                    {
                        const FSubresourceKey Key{ U.SubresourceRange.BaseMipLevel + m, U.SubresourceRange.BaseArrayLayer + l };
                        ERHIAccess* Found = nullptr;
                        for (auto& Pair : Tex.SubresourceStates)
                        {
                            if (Pair.first == Key) { Found = &Pair.second; break; }
                        }
                        const ERHIAccess Prev = Found ? *Found : Tex.CurrentAccess;
                        if (NeedsBarrier(Prev, U.Access) || bAliasing)
                        {
                            Batch.TextureBarriers.push_back({
                                Tex.PhysicalTexture,
                                bAliasing ? Tex.AliasPrevAccess : Prev,
                                U.Access, Key.Mip, 1u, Key.Layer, 1u,
                                bAliasing
                            });
                            ++EmittedBarrierCount;
                        }
                        if (Found) *Found = U.Access;
                        else Tex.SubresourceStates.push_back({ Key, U.Access });
                    }
                }
                Tex.bPendingAliasingBarrier = false;
                return;
            }

            if (std::find(SeenTex.begin(), SeenTex.end(), U.Texture.Index) != SeenTex.end()) return;
            if (NeedsBarrier(Tex.CurrentAccess, U.Access) || Tex.bPendingAliasingBarrier)
            {
                Batch.TextureBarriers.push_back({
                    Tex.PhysicalTexture,
                    Tex.bPendingAliasingBarrier ? Tex.AliasPrevAccess : Tex.CurrentAccess,
                    U.Access,
                    0u, UINT32_MAX, 0u, UINT32_MAX,
                    Tex.bPendingAliasingBarrier
                });
                Tex.bPendingAliasingBarrier = false;
                Tex.CurrentAccess = U.Access;
                SeenTex.push_back(U.Texture.Index);
                ++EmittedBarrierCount;
            }
        };

        auto QueueBufTransition = [&](const FRDGBufferUsage& U)
        {
            if (!U.Buffer.IsValid()) return;
            if (std::find(SeenBuf.begin(), SeenBuf.end(), U.Buffer.Index) != SeenBuf.end()) return;
            auto& Buf = Buffers[U.Buffer.Index];
            if (Buf.PhysicalBuffer && (NeedsBarrier(Buf.CurrentAccess, U.Access) || Buf.bPendingAliasingBarrier))
            {
                Batch.BufferBarriers.push_back({
                    Buf.PhysicalBuffer,
                    Buf.bPendingAliasingBarrier ? Buf.AliasPrevAccess : Buf.CurrentAccess,
                    U.Access,
                    Buf.bPendingAliasingBarrier
                });
                Buf.bPendingAliasingBarrier = false;
                Buf.CurrentAccess = U.Access;
                SeenBuf.push_back(U.Buffer.Index);
                ++EmittedBarrierCount;
            }
            else
            {
                SeenBuf.push_back(U.Buffer.Index);
            }
        };

        // Coalesce same-pass whole-resource texture usages and buffer usages so read+write masks merge
        TArray<FRDGTextureUsage> MergedTexUsages;
        MergedTexUsages.reserve(Pass.Writes.size() + Pass.Reads.size());
        auto AppendMergedTex = [&](const FRDGTextureUsage& U)
        {
            if (!U.Texture.IsValid()) return;
            if (U.SubresourceRange.IsWholeResource() && !Textures[U.Texture.Index].bUseSubresourceStates)
            {
                for (auto& Existing : MergedTexUsages)
                {
                    if (Existing.Texture == U.Texture && Existing.SubresourceRange.IsWholeResource())
                    {
                        Existing.Access = Existing.Access | U.Access;
                        return;
                    }
                }
            }
            MergedTexUsages.push_back(U);
        };
        for (const auto& W : Pass.Writes) AppendMergedTex(W);
        for (const auto& R : Pass.Reads)  AppendMergedTex(R);

        TArray<FRDGBufferUsage> MergedBufUsages;
        MergedBufUsages.reserve(Pass.BufferWrites.size() + Pass.BufferReads.size());
        auto AppendMergedBuf = [&](const FRDGBufferUsage& U)
        {
            if (!U.Buffer.IsValid()) return;
            for (auto& Existing : MergedBufUsages)
            {
                if (Existing.Buffer == U.Buffer)
                {
                    Existing.Access = Existing.Access | U.Access;
                    return;
                }
            }
            MergedBufUsages.push_back(U);
        };
        for (const auto& W : Pass.BufferWrites) AppendMergedBuf(W);
        for (const auto& R : Pass.BufferReads)  AppendMergedBuf(R);

        // Compute unique timestamp key to prevent collisions when multiple passes share a name
        uint32& NameSeq = PassNameCounts[Pass.Name];
        ++NameSeq;
        Pass.TimestampKey = (NameSeq == 1u) ? Pass.Name : (Pass.Name + "#" + std::to_string(NameSeq));

        const bool bCapturePass = (PassSnapshotHook != nullptr) &&
            PassSnapshotHook->ShouldCapturePass(OrderIdx, Pass.StageId, Pass.Name);

        // Pre-pass input snapshot (BEFORE QueueTexTransition mutates Tex.CurrentAccess & BEFORE GPU timestamp)
        TMap<uint32, FString> CapturedInputKeys;
        if (bCapturePass)
        {
            TArray<uint32> SeenInTex;
            for (const auto& R : Pass.Reads)
            {
                if (!R.Texture.IsValid() || R.Texture.Index >= Textures.size()) continue;
                if (std::find(SeenInTex.begin(), SeenInTex.end(), R.Texture.Index) != SeenInTex.end()) continue;
                SeenInTex.push_back(R.Texture.Index);

                auto& Tex = Textures[R.Texture.Index];
                if (!Tex.PhysicalTexture || Tex.Desc.Depth > 1 ||
                    !EnumHasAnyFlags(Tex.Desc.Usage, ETextureUsageFlags::Sampled))
                {
                    continue;
                }
                const FString SnapKey = "In_" + std::to_string(OrderIdx) + "_" + Tex.Name;
                if (Tex.bUseSubresourceStates)
                {
                    const FSubresourceKey Key0{ 0, 0 };
                    ERHIAccess PrevSub = Tex.InitialAccess;
                    bool bFoundSub = false;
                    for (auto& Pair : Tex.SubresourceStates)
                    {
                        if (Pair.first == Key0) { PrevSub = Pair.second; bFoundSub = true; break; }
                    }
                    if (PrevSub == ERHIAccess::Unknown) continue;
                    ERHIAccess TempAccess = PrevSub;
                    PassSnapshotHook->CaptureTexture(RHICmdList, SnapKey, Tex.PhysicalTexture, Tex.Desc, TempAccess, /*bIsOutput=*/false, /*bMip0Only=*/true);
                    if (bFoundSub)
                    {
                        for (auto& Pair : Tex.SubresourceStates)
                            if (Pair.first == Key0) { Pair.second = TempAccess; break; }
                    }
                    else
                    {
                        Tex.SubresourceStates.push_back({ Key0, TempAccess });
                    }
                }
                else
                {
                    if (Tex.CurrentAccess == ERHIAccess::Unknown) continue;
                    PassSnapshotHook->CaptureTexture(RHICmdList, SnapKey, Tex.PhysicalTexture, Tex.Desc, Tex.CurrentAccess, /*bIsOutput=*/false, /*bMip0Only=*/false);
                }
                CapturedInputKeys[R.Texture.Index] = SnapKey;
            }
        }

        // Pre-pass input buffer snapshot (BEFORE QueueBufTransition mutates Buf.CurrentAccess)
        TMap<uint32, FString> CapturedInBufKeys;
        {
            TArray<uint32> SeenInBuf;
            for (const auto& R : Pass.BufferReads)
            {
                if (!R.Buffer.IsValid() || R.Buffer.Index >= Buffers.size()) continue;
                if (std::find(SeenInBuf.begin(), SeenInBuf.end(), R.Buffer.Index) != SeenInBuf.end()) continue;
                SeenInBuf.push_back(R.Buffer.Index);

                auto& Buf = Buffers[R.Buffer.Index];
                const FString SnapKey = "BufIn_" + std::to_string(OrderIdx) + "_" + Buf.Name;
                CapturedInBufKeys[R.Buffer.Index] = SnapKey;
                if (bCapturePass && Buf.PhysicalBuffer && Buf.CurrentAccess != ERHIAccess::Unknown &&
                    PassSnapshotHook->ShouldCaptureBuffer(SnapKey))
                {
                    PassSnapshotHook->CaptureBuffer(RHICmdList, SnapKey, Buf.PhysicalBuffer, Buf.Desc, Buf.CurrentAccess, /*bIsOutput=*/false);
                }
            }
        }

        for (const auto& U : MergedTexUsages) QueueTexTransition(U);
        for (const auto& U : MergedBufUsages) QueueBufTransition(U);

        if (!Batch.IsEmpty())
        {
            RHICmdList.SubmitBarrierBatch(Batch);
        }

        if (bEnableTimestamps && GDynamicRHI)
        {
            RHICmdList.BeginGpuTimestamp(Pass.TimestampKey);
        }

        const FRHICommandWorkCounters CountersBefore = RHICmdList.GetWorkCounters();
        const size_t SubOpStart = RHICmdList.GetRecordedSubOps().size();
        if (Pass.ExecuteFn)
        {
            FRDGPassExecuteContext Ctx{
                RHICmdList,
                [this](FRDGTextureHandle H) { return ResolveTexture(H); },
                [this](FRDGBufferHandle H) { return ResolveBuffer(H); }
            };
            Pass.ExecuteFn(Ctx);
        }
        const FRHICommandWorkCounters CountersAfter = RHICmdList.GetWorkCounters();
        const auto& AllSubOps = RHICmdList.GetRecordedSubOps();
        const size_t SubOpEnd = AllSubOps.size();

        if (bEnableTimestamps && GDynamicRHI)
        {
            RHICmdList.EndGpuTimestamp(Pass.TimestampKey);
        }

        // Post-pass immediate output snapshot (AFTER EndGpuTimestamp, BEFORE transient pool Release)
        TMap<uint32, FString> CapturedOutputKeys;
        if (bCapturePass)
        {
            TArray<uint32> SeenOutTex;
            for (const auto& W : Pass.Writes)
            {
                if (!W.Texture.IsValid() || W.Texture.Index >= Textures.size()) continue;
                if (std::find(SeenOutTex.begin(), SeenOutTex.end(), W.Texture.Index) != SeenOutTex.end()) continue;
                SeenOutTex.push_back(W.Texture.Index);

                auto& Tex = Textures[W.Texture.Index];
                if (!Tex.PhysicalTexture || Tex.Desc.Depth > 1 ||
                    !EnumHasAnyFlags(Tex.Desc.Usage, ETextureUsageFlags::Sampled))
                {
                    continue;
                }
                const FString SnapKey = "Out_" + std::to_string(OrderIdx) + "_" + Tex.Name;
                if (Tex.bUseSubresourceStates)
                {
                    const FSubresourceKey Key0{ 0, 0 };
                    ERHIAccess PrevSub = Tex.InitialAccess;
                    bool bFoundSub = false;
                    for (auto& Pair : Tex.SubresourceStates)
                    {
                        if (Pair.first == Key0) { PrevSub = Pair.second; bFoundSub = true; break; }
                    }
                    ERHIAccess TempAccess = PrevSub;
                    PassSnapshotHook->CaptureTexture(RHICmdList, SnapKey, Tex.PhysicalTexture, Tex.Desc, TempAccess, /*bIsOutput=*/true, /*bMip0Only=*/true);
                    if (bFoundSub)
                    {
                        for (auto& Pair : Tex.SubresourceStates)
                            if (Pair.first == Key0) { Pair.second = TempAccess; break; }
                    }
                    else
                    {
                        Tex.SubresourceStates.push_back({ Key0, TempAccess });
                    }
                }
                else
                {
                    PassSnapshotHook->CaptureTexture(RHICmdList, SnapKey, Tex.PhysicalTexture, Tex.Desc, Tex.CurrentAccess, /*bIsOutput=*/true, /*bMip0Only=*/false);
                }
                CapturedOutputKeys[W.Texture.Index] = SnapKey;
            }
        }

        // Post-pass immediate output buffer snapshot (AFTER EndGpuTimestamp, BEFORE transient Release)
        TMap<uint32, FString> CapturedOutBufKeys;
        {
            TArray<uint32> SeenOutBuf;
            for (const auto& W : Pass.BufferWrites)
            {
                if (!W.Buffer.IsValid() || W.Buffer.Index >= Buffers.size()) continue;
                if (std::find(SeenOutBuf.begin(), SeenOutBuf.end(), W.Buffer.Index) != SeenOutBuf.end()) continue;
                SeenOutBuf.push_back(W.Buffer.Index);

                auto& Buf = Buffers[W.Buffer.Index];
                const FString SnapKey = "BufOut_" + std::to_string(OrderIdx) + "_" + Buf.Name;
                CapturedOutBufKeys[W.Buffer.Index] = SnapKey;
                if (bCapturePass && Buf.PhysicalBuffer && Buf.CurrentAccess != ERHIAccess::Unknown &&
                    PassSnapshotHook->ShouldCaptureBuffer(SnapKey))
                {
                    PassSnapshotHook->CaptureBuffer(RHICmdList, SnapKey, Buf.PhysicalBuffer, Buf.Desc, Buf.CurrentAccess, /*bIsOutput=*/true);
                }
            }
        }

        // Record 1:1 executed pass info (deduplicated transient/persistent bytes)
        {
            FRDGExecutedPassInfo Info;
            Info.ExecutionOrderIndex = OrderIdx;
            Info.StageId = Pass.StageId;
            Info.PassName = Pass.Name;
            Info.TimestampKey = Pass.TimestampKey;
            Info.RenderPassCount = CountersAfter.BeginRenderingCount - CountersBefore.BeginRenderingCount;
            Info.DrawCalls = CountersAfter.DrawCount - CountersBefore.DrawCount;
            Info.Dispatches = CountersAfter.DispatchCount - CountersBefore.DispatchCount;
            Info.TransferOps = CountersAfter.TransferCount - CountersBefore.TransferCount;
            const uint32 NativeOps = CountersAfter.CustomNativeCount - CountersBefore.CustomNativeCount;
            const bool bHasRaster = (Info.RenderPassCount > 0 || Info.DrawCalls > 0);
            const bool bHasCompute = (Info.Dispatches > 0);
            if (bHasRaster && bHasCompute) Info.ExecKind = ERDGPassExecKind::RasterAndCompute;
            else if (bHasRaster) Info.ExecKind = ERDGPassExecKind::Raster;
            else if (bHasCompute) Info.ExecKind = ERDGPassExecKind::Compute;
            else if (Info.TransferOps > 0) Info.ExecKind = ERDGPassExecKind::Transfer;
            else if (NativeOps > 0) Info.ExecKind = ERDGPassExecKind::Native;
            else Info.ExecKind = ERDGPassExecKind::Empty;

            if (SubOpEnd > SubOpStart)
            {
                Info.SubOps.assign(AllSubOps.begin() + SubOpStart, AllSubOps.begin() + SubOpEnd);
            }

            TArray<uint32> SeenResTex;
            TArray<uint32> SeenResBuf;
            auto AccumTexBytes = [&](uint32 TexIdx)
            {
                if (std::find(SeenResTex.begin(), SeenResTex.end(), TexIdx) != SeenResTex.end()) return;
                SeenResTex.push_back(TexIdx);
                const auto& Tex = Textures[TexIdx];
                const uint64 Bytes = FRDGTexturePool::EstimateTextureBytes(Tex.Desc);
                if (Tex.bExternal) Info.PersistentBytes += Bytes;
                else Info.TransientBytes += Bytes;
            };
            auto AccumBufBytes = [&](uint32 BufIdx)
            {
                if (std::find(SeenResBuf.begin(), SeenResBuf.end(), BufIdx) != SeenResBuf.end()) return;
                SeenResBuf.push_back(BufIdx);
                const auto& Buf = Buffers[BufIdx];
                if (Buf.bExternal) Info.PersistentBytes += Buf.Desc.SizeBytes;
                else Info.TransientBytes += Buf.Desc.SizeBytes;
            };

            for (const auto& R : Pass.Reads)
            {
                if (!R.Texture.IsValid() || R.Texture.Index >= Textures.size()) continue;
                const auto& Tex = Textures[R.Texture.Index];
                AccumTexBytes(R.Texture.Index);
                FRDGPassResourceRef Ref;
                Ref.Name = Tex.Name;
                Ref.bIsTexture = true;
                Ref.bIsTransient = !Tex.bExternal;
                Ref.bIsAliased = Tex.bAliased;
                Ref.Format = Tex.Desc.Format;
                Ref.Width = Tex.Desc.Width;
                Ref.Height = Tex.Desc.Height;
                Ref.Depth = Tex.Desc.Depth;
                Ref.MipLevels = Tex.Desc.MipLevels;
                Ref.ArrayLayers = Tex.Desc.ArrayLayers;
                Ref.SizeBytes = FRDGTexturePool::EstimateTextureBytes(Tex.Desc);
                Ref.Access = R.Access;
                auto ItK = CapturedInputKeys.find(R.Texture.Index);
                if (ItK != CapturedInputKeys.end()) Ref.SnapshotKey = ItK->second;
                Info.Inputs.push_back(std::move(Ref));
            }
            for (const auto& R : Pass.BufferReads)
            {
                if (!R.Buffer.IsValid() || R.Buffer.Index >= Buffers.size()) continue;
                const auto& Buf = Buffers[R.Buffer.Index];
                AccumBufBytes(R.Buffer.Index);
                FRDGPassResourceRef Ref;
                Ref.Name = Buf.Name;
                Ref.bIsTexture = false;
                Ref.bIsTransient = !Buf.bExternal;
                Ref.bIsAliased = Buf.bAliased;
                Ref.SizeBytes = Buf.Desc.SizeBytes;
                Ref.Access = R.Access;
                auto ItBK = CapturedInBufKeys.find(R.Buffer.Index);
                if (ItBK != CapturedInBufKeys.end()) Ref.SnapshotKey = ItBK->second;
                Info.Inputs.push_back(std::move(Ref));
            }
            for (const auto& W : Pass.Writes)
            {
                if (!W.Texture.IsValid() || W.Texture.Index >= Textures.size()) continue;
                const auto& Tex = Textures[W.Texture.Index];
                AccumTexBytes(W.Texture.Index);
                FRDGPassResourceRef Ref;
                Ref.Name = Tex.Name;
                Ref.bIsTexture = true;
                Ref.bIsTransient = !Tex.bExternal;
                Ref.bIsAliased = Tex.bAliased;
                Ref.Format = Tex.Desc.Format;
                Ref.Width = Tex.Desc.Width;
                Ref.Height = Tex.Desc.Height;
                Ref.Depth = Tex.Desc.Depth;
                Ref.MipLevels = Tex.Desc.MipLevels;
                Ref.ArrayLayers = Tex.Desc.ArrayLayers;
                Ref.SizeBytes = FRDGTexturePool::EstimateTextureBytes(Tex.Desc);
                Ref.Access = W.Access;
                auto ItK = CapturedOutputKeys.find(W.Texture.Index);
                if (ItK != CapturedOutputKeys.end()) Ref.SnapshotKey = ItK->second;
                Info.Outputs.push_back(std::move(Ref));
            }
            for (const auto& W : Pass.BufferWrites)
            {
                if (!W.Buffer.IsValid() || W.Buffer.Index >= Buffers.size()) continue;
                const auto& Buf = Buffers[W.Buffer.Index];
                AccumBufBytes(W.Buffer.Index);
                FRDGPassResourceRef Ref;
                Ref.Name = Buf.Name;
                Ref.bIsTexture = false;
                Ref.bIsTransient = !Buf.bExternal;
                Ref.bIsAliased = Buf.bAliased;
                Ref.SizeBytes = Buf.Desc.SizeBytes;
                Ref.Access = W.Access;
                auto ItBK = CapturedOutBufKeys.find(W.Buffer.Index);
                if (ItBK != CapturedOutBufKeys.end()) Ref.SnapshotKey = ItBK->second;
                Info.Outputs.push_back(std::move(Ref));
            }
            ExecutedReport.Passes.push_back(std::move(Info));
        }

        if (Pass.SignalOwnQueueTimeline > 0)
        {
            RHICmdList.EnqueueQueueSignal(Pass.Queue, Pass.SignalOwnQueueTimeline);
        }
        ++ExecutedPassCount;

        // Release non-extracted transient resources whose lifetime ended at OrderIdx, remembering LastAccess
        for (auto& Tex : Textures)
        {
            if (Tex.bLive && !Tex.bExternal && !Tex.bExtract && !Tex.bAliased && Tex.PhysicalTexture && Tex.LastPass == static_cast<int32>(OrderIdx))
            {
                ActivePool->Release(Tex.PhysicalTexture, Tex.CurrentAccess);
            }
        }
        for (auto& Buf : Buffers)
        {
            if (Buf.bLive && !Buf.bExternal && !Buf.bExtract && !Buf.bAliased && Buf.PhysicalBuffer && Buf.LastPass == static_cast<int32>(OrderIdx))
            {
                ActiveBufferPool->Release(Buf.PhysicalBuffer, Buf.CurrentAccess);
            }
        }
    }

    // Batch all final extraction transitions (Textures & Buffers)
    FRHIBarrierBatch ExtractBatch;
    for (auto& Tex : Textures)
    {
        if (Tex.bExtract && Tex.PhysicalTexture && Tex.CurrentAccess != Tex.ExtractFinalAccess)
        {
            ExtractBatch.TextureBarriers.push_back({ Tex.PhysicalTexture, Tex.CurrentAccess, Tex.ExtractFinalAccess });
            Tex.CurrentAccess = Tex.ExtractFinalAccess;
        }
    }
    for (auto& Buf : Buffers)
    {
        if (Buf.bExtract && Buf.PhysicalBuffer && Buf.CurrentAccess != Buf.ExtractFinalAccess)
        {
            ExtractBatch.BufferBarriers.push_back({ Buf.PhysicalBuffer, Buf.CurrentAccess, Buf.ExtractFinalAccess });
            Buf.CurrentAccess = Buf.ExtractFinalAccess;
        }
    }
    if (!ExtractBatch.IsEmpty())
    {
        RHICmdList.SubmitBarrierBatch(ExtractBatch);
    }

    ExecutedReport.ActivePassCount = ExecutedPassCount;
    ExecutedReport.PeakTransientBytes = GetPeakTransientBytes();

    // Safety release: ensure every acquired non-external, non-extracted transient resource returns to the pool
    for (auto& Tex : Textures)
    {
        if (Tex.bLive && !Tex.bExternal && !Tex.bExtract && !Tex.bAliased && Tex.PhysicalTexture)
        {
            ActivePool->Release(Tex.PhysicalTexture, Tex.CurrentAccess);
        }
    }
    for (auto& Buf : Buffers)
    {
        if (Buf.bLive && !Buf.bExternal && !Buf.bExtract && !Buf.bAliased && Buf.PhysicalBuffer)
        {
            ActiveBufferPool->Release(Buf.PhysicalBuffer, Buf.CurrentAccess);
        }
    }
}

FRHITextureRef FRDGBuilder::ResolveTexture(FRDGTextureHandle Handle) const
{
    if (!Handle.IsValid() || Handle.Index >= Textures.size())
    {
        return nullptr;
    }
    return Textures[Handle.Index].PhysicalTexture;
}

FRHIBufferRef FRDGBuilder::ResolveBuffer(FRDGBufferHandle Handle) const
{
    if (!Handle.IsValid() || Handle.Index >= Buffers.size())
    {
        return nullptr;
    }
    return Buffers[Handle.Index].PhysicalBuffer;
}

bool FRDGBuilder::WasPassCulled(const FString& PassName) const
{
    for (const auto& P : Passes)
    {
        if (P.Name == PassName)
        {
            return P.bCulled;
        }
    }
    return false;
}

bool FRDGBuilder::DoesPassDependOn(const FString& PassName, const FString& DependencyName) const
{
    int32 TargetIdx = -1;
    int32 DepIdx = -1;
    for (uint32 i = 0; i < Passes.size(); ++i)
    {
        if (Passes[i].Name == PassName) TargetIdx = static_cast<int32>(i);
        if (Passes[i].Name == DependencyName) DepIdx = static_cast<int32>(i);
    }
    if (TargetIdx < 0 || DepIdx < 0) return false;
    const auto& Deps = Passes[static_cast<size_t>(TargetIdx)].DependsOnPasses;
    return std::find(Deps.begin(), Deps.end(), static_cast<uint32>(DepIdx)) != Deps.end();
}

FRDGCompiledGraphSnapshot FRDGBuilder::CaptureCompiledGraph(uint64 FrameIndex) const
{
    FRDGCompiledGraphSnapshot Snap;
    Snap.FrameIndex = FrameIndex;
    Snap.CulledPassCount = CulledPassCount;
    Snap.PeakTransientBytes = GetPeakTransientBytes();
    Snap.Passes.reserve(Passes.size());

    auto AppendUnique = [](TArray<FString>& List, const FString& Name)
    {
        if (!Name.empty() && std::find(List.begin(), List.end(), Name) == List.end())
        {
            List.push_back(Name);
        }
    };

    for (uint32 i = 0; i < Passes.size(); ++i)
    {
        const auto& P = Passes[i];
        FRDGCompiledPassNode Node;
        Node.PassIndex = i;
        Node.Name = P.Name;
        Node.bCulled = P.bCulled;
        Node.DependsOnPasses = P.DependsOnPasses;

        for (const auto& R : P.Reads)
        {
            if (R.Texture.IsValid() && R.Texture.Index < Textures.size())
            {
                AppendUnique(Node.ReadResources, Textures[R.Texture.Index].Name);
            }
        }
        for (const auto& R : P.BufferReads)
        {
            if (R.Buffer.IsValid() && R.Buffer.Index < Buffers.size())
            {
                AppendUnique(Node.ReadResources, Buffers[R.Buffer.Index].Name);
            }
        }
        for (const auto& W : P.Writes)
        {
            if (W.Texture.IsValid() && W.Texture.Index < Textures.size())
            {
                AppendUnique(Node.WriteResources, Textures[W.Texture.Index].Name);
            }
        }
        for (const auto& W : P.BufferWrites)
        {
            if (W.Buffer.IsValid() && W.Buffer.Index < Buffers.size())
            {
                AppendUnique(Node.WriteResources, Buffers[W.Buffer.Index].Name);
            }
        }

        if (!Node.bCulled)
        {
            ++Snap.ActivePassCount;
        }
        Snap.Passes.push_back(std::move(Node));
    }

    return Snap;
}
