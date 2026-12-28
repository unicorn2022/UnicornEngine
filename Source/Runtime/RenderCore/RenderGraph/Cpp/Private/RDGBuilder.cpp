#include "RDGBuilder.h"
#include "DynamicRHI.h"

DEFINE_LOG_CATEGORY(LogRDG);

uint64 FRDGTexturePool::EstimateTextureBytes(const FRHITextureDesc& Desc)
{
    uint64 Bpp = 4;
    switch (Desc.Format)
    {
    case EPixelFormat::R8_UNORM:            Bpp = 1; break;
    case EPixelFormat::R16G16_SFLOAT:       Bpp = 4; break;
    case EPixelFormat::R16G16B16A16_UNORM:  Bpp = 8; break;
    case EPixelFormat::R16G16B16A16_SFLOAT: Bpp = 8; break;
    case EPixelFormat::D32_SFLOAT:          Bpp = 4; break;
    default:                                Bpp = 4; break;
    }
    return static_cast<uint64>(Desc.Width) * Desc.Height * Desc.Depth * Bpp;
}

FRHITextureRef FRDGTexturePool::Acquire(const FRHITextureDesc& Desc, ERHIAccess* OutLastAccess)
{
    for (auto& E : Entries)
    {
        if (!E.bInUse && E.Texture)
        {
            const auto& ED = E.Texture->GetDesc();
            if (ED.Width == Desc.Width && ED.Height == Desc.Height &&
                ED.Format == Desc.Format && ED.Usage == Desc.Usage && ED.MipLevels == Desc.MipLevels)
            {
                E.bInUse = true;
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
    Entries.push_back({ NewTex, Bytes, ERHIAccess::Unknown, true });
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
            CurrentInUseBytes = (CurrentInUseBytes >= E.Bytes) ? (CurrentInUseBytes - E.Bytes) : 0;
            return;
        }
    }
}

void FRDGTexturePool::ResetAll()
{
    Entries.clear();
    CurrentInUseBytes = 0;
    TransientPeakBytes = 0;
    ReusedCount = 0;
    CreatedCount = 0;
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
    Entries.push_back({ NewBuf, Desc.SizeBytes, Desc.Usage, ERHIAccess::Unknown, true });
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
            CurrentInUseBytes = (CurrentInUseBytes >= E.Bytes) ? (CurrentInUseBytes - E.Bytes) : 0;
            return;
        }
    }
}

void FRDGBufferPool::ResetAll()
{
    Entries.clear();
    CurrentInUseBytes = 0;
    TransientPeakBytes = 0;
}

// ============================================================================
// FRDGBuilder
// ============================================================================
bool FRDGBuilder::IsWriteAccess(ERHIAccess Access)
{
    return Access == ERHIAccess::RTV ||
           Access == ERHIAccess::DSVWrite ||
           Access == ERHIAccess::UAVGraphics ||
           Access == ERHIAccess::UAVCompute ||
           Access == ERHIAccess::CopyDst;
}

bool FRDGBuilder::NeedsBarrier(ERHIAccess Before, ERHIAccess After)
{
    // Always synchronize when state changes, or across consecutive write/UAV accesses (e.g. UAVCompute -> UAVCompute)
    return (Before != After) || IsWriteAccess(Before);
}

FRDGBuilder::FRDGBuilder(FRDGTexturePool* InExternalPool, bool bInEnableTimestamps)
    : ActivePool(InExternalPool ? InExternalPool : &OwnedPool)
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

    // Texture dependencies: RAW (read after write), WAW (write after write), WAR (write after read)
    for (const auto& R : TexReads)
    {
        if (!R.Texture.IsValid()) continue;
        auto& T = Textures[R.Texture.Index];
        if (T.LastWriterPass >= 0) AddDepUnique(static_cast<uint32>(T.LastWriterPass));
    }
    for (const auto& W : TexWrites)
    {
        if (!W.Texture.IsValid()) continue;
        auto& T = Textures[W.Texture.Index];
        if (T.LastWriterPass >= 0) AddDepUnique(static_cast<uint32>(T.LastWriterPass));
        for (uint32 Reader : T.LastReaderPasses) AddDepUnique(Reader);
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
        if (std::find(T.LastReaderPasses.begin(), T.LastReaderPasses.end(), PassIdx) == T.LastReaderPasses.end())
        {
            T.LastReaderPasses.push_back(PassIdx);
        }
    }
    for (const auto& W : TexWrites)
    {
        if (!W.Texture.IsValid()) continue;
        auto& T = Textures[W.Texture.Index];
        T.LastWriterPass = static_cast<int32>(PassIdx);
        T.LastReaderPasses.clear();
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
            continue;
        }
        for (const auto& R : Passes[i].Reads)
        {
            if (!R.Texture.IsValid()) continue;
            auto& T = Textures[R.Texture.Index];
            T.bLive = true;
            T.FirstPass = std::min(T.FirstPass, static_cast<int32>(i));
            T.LastPass = std::max(T.LastPass, static_cast<int32>(i));
        }
        for (const auto& W : Passes[i].Writes)
        {
            if (!W.Texture.IsValid()) continue;
            auto& T = Textures[W.Texture.Index];
            T.bLive = true;
            T.FirstPass = std::min(T.FirstPass, static_cast<int32>(i));
            T.LastPass = std::max(T.LastPass, static_cast<int32>(i));
        }
        for (const auto& R : Passes[i].BufferReads)
        {
            if (!R.Buffer.IsValid()) continue;
            auto& B = Buffers[R.Buffer.Index];
            B.bLive = true;
            B.FirstPass = std::min(B.FirstPass, static_cast<int32>(i));
            B.LastPass = std::max(B.LastPass, static_cast<int32>(i));
        }
        for (const auto& W : Passes[i].BufferWrites)
        {
            if (!W.Buffer.IsValid()) continue;
            auto& B = Buffers[W.Buffer.Index];
            B.bLive = true;
            B.FirstPass = std::min(B.FirstPass, static_cast<int32>(i));
            B.LastPass = std::max(B.LastPass, static_cast<int32>(i));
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
    AcquiredThisFrame.clear();

    for (uint32 i = 0; i < Passes.size(); ++i)
    {
        auto& Pass = Passes[i];
        if (Pass.bCulled)
        {
            continue;
        }

        // Acquire transient textures & buffers whose lifetime begins at pass i
        for (auto& Tex : Textures)
        {
            if (Tex.bLive && !Tex.bExternal && !Tex.PhysicalTexture && Tex.FirstPass == static_cast<int32>(i))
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
        for (auto& Buf : Buffers)
        {
            if (Buf.bLive && !Buf.bExternal && !Buf.PhysicalBuffer && Buf.FirstPass == static_cast<int32>(i))
            {
                ERHIAccess PoolLastAccess = ERHIAccess::Unknown;
                Buf.PhysicalBuffer = BufferPool.Acquire(Buf.Desc, &PoolLastAccess);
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
            if (std::find(SeenTex.begin(), SeenTex.end(), U.Texture.Index) != SeenTex.end()) return;
            auto& Tex = Textures[U.Texture.Index];
            if (Tex.PhysicalTexture && NeedsBarrier(Tex.CurrentAccess, U.Access))
            {
                Batch.TextureBarriers.push_back({ Tex.PhysicalTexture, Tex.CurrentAccess, U.Access });
                Tex.CurrentAccess = U.Access;
                SeenTex.push_back(U.Texture.Index);
            }
        };

        auto QueueBufTransition = [&](const FRDGBufferUsage& U)
        {
            if (!U.Buffer.IsValid()) return;
            if (std::find(SeenBuf.begin(), SeenBuf.end(), U.Buffer.Index) != SeenBuf.end()) return;
            auto& Buf = Buffers[U.Buffer.Index];
            if (Buf.PhysicalBuffer && NeedsBarrier(Buf.CurrentAccess, U.Access))
            {
                Batch.BufferBarriers.push_back({ Buf.PhysicalBuffer, Buf.CurrentAccess, U.Access });
                Buf.CurrentAccess = U.Access;
                SeenBuf.push_back(U.Buffer.Index);
            }
        };

        for (const auto& W : Pass.Writes)       QueueTexTransition(W);
        for (const auto& R : Pass.Reads)        QueueTexTransition(R);
        for (const auto& W : Pass.BufferWrites) QueueBufTransition(W);
        for (const auto& R : Pass.BufferReads)  QueueBufTransition(R);

        if (!Batch.IsEmpty())
        {
            RHICmdList.SubmitBarrierBatch(Batch);
        }

        if (bEnableTimestamps && GDynamicRHI)
        {
            RHICmdList.BeginGpuTimestamp(Pass.Name);
        }

        if (Pass.ExecuteFn)
        {
            FRDGPassExecuteContext Ctx{
                RHICmdList,
                [this](FRDGTextureHandle H) { return ResolveTexture(H); },
                [this](FRDGBufferHandle H) { return ResolveBuffer(H); }
            };
            Pass.ExecuteFn(Ctx);
        }

        if (bEnableTimestamps && GDynamicRHI)
        {
            RHICmdList.EndGpuTimestamp(Pass.Name);
        }

        ++ExecutedPassCount;

        // Release non-extracted transient resources whose lifetime ended at pass i, remembering LastAccess
        for (auto& Tex : Textures)
        {
            if (Tex.bLive && !Tex.bExternal && !Tex.bExtract && Tex.PhysicalTexture && Tex.LastPass == static_cast<int32>(i))
            {
                ActivePool->Release(Tex.PhysicalTexture, Tex.CurrentAccess);
            }
        }
        for (auto& Buf : Buffers)
        {
            if (Buf.bLive && !Buf.bExternal && !Buf.bExtract && Buf.PhysicalBuffer && Buf.LastPass == static_cast<int32>(i))
            {
                BufferPool.Release(Buf.PhysicalBuffer, Buf.CurrentAccess);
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

    // Safety release: ensure every acquired non-external, non-extracted transient resource returns to the pool
    for (auto& Tex : Textures)
    {
        if (Tex.bLive && !Tex.bExternal && !Tex.bExtract && Tex.PhysicalTexture)
        {
            ActivePool->Release(Tex.PhysicalTexture, Tex.CurrentAccess);
        }
    }
    for (auto& Buf : Buffers)
    {
        if (Buf.bLive && !Buf.bExternal && !Buf.bExtract && Buf.PhysicalBuffer)
        {
            BufferPool.Release(Buf.PhysicalBuffer, Buf.CurrentAccess);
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
