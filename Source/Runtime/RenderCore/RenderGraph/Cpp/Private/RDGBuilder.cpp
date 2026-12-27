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

FRHITextureRef FRDGTexturePool::Acquire(const FRHITextureDesc& Desc)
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
                return E.Texture;
            }
        }
    }

    if (!GDynamicRHI)
    {
        return nullptr;
    }

    FRHITextureRef NewTex = GDynamicRHI->CreateTexture2D(Desc);
    const uint64 Bytes = EstimateTextureBytes(Desc);
    Entries.push_back({ NewTex, Bytes, true });
    CurrentInUseBytes += Bytes;
    TransientPeakBytes = std::max(TransientPeakBytes, CurrentInUseBytes);
    ++CreatedCount;
    return NewTex;
}

void FRDGTexturePool::Release(const FRHITextureRef& Texture)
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
// FRDGBuilder
// ============================================================================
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

void FRDGBuilder::AddPass(
    const FString& Name,
    const TArray<FRDGTextureUsage>& Reads,
    const TArray<FRDGTextureUsage>& Writes,
    FPassExecuteFunc ExecuteFn,
    bool bNeverCull)
{
    const uint32 PassIdx = static_cast<uint32>(Passes.size());
    FPassRecord Pass;
    Pass.Name = Name;
    Pass.Reads = Reads;
    Pass.Writes = Writes;
    Pass.ExecuteFn = std::move(ExecuteFn);
    Pass.bNeverCull = bNeverCull;

    for (const auto& R : Reads)
    {
        if (!R.Texture.IsValid()) continue;
        const int32 Producer = Textures[R.Texture.Index].LastWriterPass;
        if (Producer >= 0)
        {
            Pass.DependsOnPasses.push_back(static_cast<uint32>(Producer));
        }
    }
    for (const auto& W : Writes)
    {
        if (!W.Texture.IsValid()) continue;
        // Write-after-write chain preserves execution order for passes modifying the same resource
        const int32 PrevWriter = Textures[W.Texture.Index].LastWriterPass;
        if (PrevWriter >= 0 && static_cast<uint32>(PrevWriter) != PassIdx)
        {
            Pass.DependsOnPasses.push_back(static_cast<uint32>(PrevWriter));
        }
        Textures[W.Texture.Index].LastWriterPass = static_cast<int32>(PassIdx);
    }

    Passes.push_back(std::move(Pass));
}

void FRDGBuilder::Compile()
{
    if (bCompiled)
    {
        return;
    }

    // 1. Dead-Pass Culling: mark roots (passes writing extracted textures or marked bNeverCull)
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

        // Acquire transient textures whose lifetime begins at pass i
        for (auto& Tex : Textures)
        {
            if (Tex.bLive && !Tex.bExternal && !Tex.PhysicalTexture && Tex.FirstPass == static_cast<int32>(i))
            {
                Tex.PhysicalTexture = ActivePool->Acquire(Tex.Desc);
                if (Tex.PhysicalTexture)
                {
                    AcquiredThisFrame.push_back(Tex.PhysicalTexture);
                }
            }
        }

        // Insert automatic layout/access transitions for all Reads & Writes
        auto EmitTransition = [&](const FRDGTextureUsage& U) {
            if (!U.Texture.IsValid()) return;
            auto& Tex = Textures[U.Texture.Index];
            if (Tex.PhysicalTexture && Tex.CurrentAccess != U.Access)
            {
                RHICmdList.TransitionTexture(Tex.PhysicalTexture, Tex.CurrentAccess, U.Access);
                Tex.CurrentAccess = U.Access;
            }
        };

        for (const auto& R : Pass.Reads)  EmitTransition(R);
        for (const auto& W : Pass.Writes) EmitTransition(W);

        if (bEnableTimestamps && GDynamicRHI)
        {
            RHICmdList.BeginGpuTimestamp(Pass.Name);
        }

        if (Pass.ExecuteFn)
        {
            FRDGPassExecuteContext Ctx{
                RHICmdList,
                [this](FRDGTextureHandle H) { return ResolveTexture(H); }
            };
            Pass.ExecuteFn(Ctx);
        }

        if (bEnableTimestamps && GDynamicRHI)
        {
            RHICmdList.EndGpuTimestamp(Pass.Name);
        }

        ++ExecutedPassCount;

        // Release non-extracted transient textures whose lifetime ended at pass i
        for (auto& Tex : Textures)
        {
            if (Tex.bLive && !Tex.bExternal && !Tex.bExtract && Tex.PhysicalTexture && Tex.LastPass == static_cast<int32>(i))
            {
                ActivePool->Release(Tex.PhysicalTexture);
            }
        }
    }

    // Transition extracted textures to their requested final access (e.g. Present)
    for (auto& Tex : Textures)
    {
        if (Tex.bExtract && Tex.PhysicalTexture && Tex.CurrentAccess != Tex.ExtractFinalAccess)
        {
            RHICmdList.TransitionTexture(Tex.PhysicalTexture, Tex.CurrentAccess, Tex.ExtractFinalAccess);
            Tex.CurrentAccess = Tex.ExtractFinalAccess;
        }
    }

    // Safety release: ensure every acquired non-external, non-extracted transient texture returns to the pool
    for (auto& Tex : Textures)
    {
        if (Tex.bLive && !Tex.bExternal && !Tex.bExtract && Tex.PhysicalTexture)
        {
            ActivePool->Release(Tex.PhysicalTexture);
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
