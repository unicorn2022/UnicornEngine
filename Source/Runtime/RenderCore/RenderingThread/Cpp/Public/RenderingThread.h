#pragma once

#include "RHICommandList.h"
#include "Logging/LogMacros.h"

#include <cstddef>
#include <cstring>
#include <new>
#include <type_traits>
#include <utility>

DECLARE_LOG_CATEGORY_EXTERN(LogRenderCore, Log);

class FRenderCommandFence
{
public:
    void BeginFence();
    void Wait() const;
    bool IsComplete() const;

private:
    friend class FRenderThread;
    void Signal();

    mutable std::mutex Mutex;
    mutable std::condition_variable Cv;
    std::atomic<bool> bSignaled{ false };
};

// Double-buffered Chunked Linear Arena command stream for FIFO-ordered, zero steady-state heap allocations on GameThread.
class FRenderCommandArena
{
public:
    static constexpr size_t DefaultCapacity = 256u * 1024u; // 256 KB per chunk

    explicit FRenderCommandArena(size_t InitialCapacity = DefaultCapacity)
        : ChunkCapacity(std::max<size_t>(InitialCapacity, 1024u))
    {
        Chunks.push_back({ std::make_unique<uint8[]>(ChunkCapacity), ChunkCapacity, 0u });
    }

    ~FRenderCommandArena() { Reset(); }

    FRenderCommandArena(const FRenderCommandArena&) = delete;
    FRenderCommandArena& operator=(const FRenderCommandArena&) = delete;

    template<typename TFunc>
    void Emplace(const char* Name, TFunc&& Func)
    {
        using TDecay = std::decay_t<TFunc>;
        constexpr size_t Align = std::max<size_t>(alignof(FCommandHeader), alignof(TDecay));
        const size_t PayloadOffset = AlignUp(sizeof(FCommandHeader), alignof(TDecay));
        const size_t TotalSize = AlignUp(PayloadOffset + sizeof(TDecay), alignof(std::max_align_t));

        size_t BaseOffset = AlignUp(Chunks[ActiveChunkIndex].WriteOffset, Align);
        if (BaseOffset + TotalSize > Chunks[ActiveChunkIndex].Capacity)
        {
            // Advance through existing high-water chunks before allocating a new one.
            size_t NextIdx = ActiveChunkIndex + 1u;
            while (NextIdx < Chunks.size())
            {
                const size_t CandOffset = AlignUp(Chunks[NextIdx].WriteOffset, Align);
                if (CandOffset + TotalSize <= Chunks[NextIdx].Capacity)
                {
                    BaseOffset = CandOffset;
                    break;
                }
                ++NextIdx;
            }
            if (NextIdx == Chunks.size())
            {
                const size_t NewCap = std::max(ChunkCapacity, AlignUp(TotalSize + Align, alignof(std::max_align_t)));
                Chunks.push_back({ std::make_unique<uint8[]>(NewCap), NewCap, 0u });
                BaseOffset = 0u;
            }
            ActiveChunkIndex = NextIdx;
        }

        uint8* BasePtr = Chunks[ActiveChunkIndex].Data.get() + BaseOffset;
        auto* Header = reinterpret_cast<FCommandHeader*>(BasePtr);
        Header->Name = Name;
        Header->PayloadOffset = static_cast<uint32>(PayloadOffset);
        Header->NextPtr = nullptr;
        Header->Invoke = [](void* Ptr, FRHICommandListImmediate& CmdList)
        {
            (*static_cast<TDecay*>(Ptr))(CmdList);
        };
        Header->Destroy = [](void* Ptr)
        {
            static_cast<TDecay*>(Ptr)->~TDecay();
        };

        void* PayloadPtr = BasePtr + PayloadOffset;
        new (PayloadPtr) TDecay(std::forward<TFunc>(Func));

        // Always append strictly at tail to preserve FIFO order across chunk boundaries.
        if (!FirstHeader) FirstHeader = Header;
        if (LastHeader) LastHeader->NextPtr = Header;
        LastHeader = Header;

        Chunks[ActiveChunkIndex].WriteOffset = BaseOffset + TotalSize;
        ++CommandCount;
    }

    void ExecuteAndReset(FRHICommandListImmediate& CmdList)
    {
        for (FCommandHeader* H = FirstHeader; H != nullptr; H = H->NextPtr)
        {
            void* PayloadPtr = reinterpret_cast<uint8*>(H) + H->PayloadOffset;
            H->Invoke(PayloadPtr, CmdList);
            H->Destroy(PayloadPtr);
        }
        ResetCursors();
    }

    void Reset()
    {
        for (FCommandHeader* H = FirstHeader; H != nullptr; H = H->NextPtr)
        {
            void* PayloadPtr = reinterpret_cast<uint8*>(H) + H->PayloadOffset;
            H->Destroy(PayloadPtr);
        }
        ResetCursors();
    }

    bool IsEmpty() const { return CommandCount == 0; }
    size_t GetBytesUsed() const
    {
        size_t Sum = 0u;
        for (size_t i = 0u; i <= ActiveChunkIndex && i < Chunks.size(); ++i)
        {
            Sum += Chunks[i].WriteOffset;
        }
        return Sum;
    }
    uint32 GetCommandCount() const { return CommandCount; }
    size_t GetChunkCount() const { return Chunks.size(); }

private:
    void ResetCursors()
    {
        FirstHeader = nullptr;
        LastHeader = nullptr;
        for (auto& Chunk : Chunks)
        {
            Chunk.WriteOffset = 0u;
        }
        ActiveChunkIndex = 0u;
        CommandCount = 0u;
    }

    static size_t AlignUp(size_t Value, size_t Alignment)
    {
        return (Value + (Alignment - 1u)) & ~(Alignment - 1u);
    }

    struct FCommandHeader
    {
        const char* Name = "";
        uint32 PayloadOffset = 0;
        FCommandHeader* NextPtr = nullptr;
        void (*Invoke)(void*, FRHICommandListImmediate&) = nullptr;
        void (*Destroy)(void*) = nullptr;
    };

    struct FChunk
    {
        std::unique_ptr<uint8[]> Data;
        size_t Capacity = 0;
        size_t WriteOffset = 0;
    };

    size_t ChunkCapacity = DefaultCapacity;
    TArray<FChunk> Chunks;
    size_t ActiveChunkIndex = 0;
    FCommandHeader* FirstHeader = nullptr;
    FCommandHeader* LastHeader = nullptr;
    uint32 CommandCount = 0;
};

// Render Thread owner modeled after UE's RenderingThread, backed by double-buffered Linear Arena
class FRenderThread
{
public:
    static FRenderThread& Get();

    void Start();
    void Stop();
    bool IsRunning() const { return bRunning.load(std::memory_order_acquire); }

    template<typename TFunc>
    void EnqueueCommand(const char* Name, TFunc&& Func)
    {
        if (!bRunning.load(std::memory_order_acquire))
        {
            FRHICommandListImmediate Imm;
            Func(Imm);
            return;
        }
        // M37-2 (RHI-05): Lock-free enqueue on GameThread into private StagingArena;
        // swapped & notified once per batch in SubmitPendingCommands()/Flush().
        if (bHasOwnerThread.load(std::memory_order_acquire) && std::this_thread::get_id() == OwnerThreadId)
        {
            GameThreadStagingArena->Emplace(Name, std::forward<TFunc>(Func));
            return;
        }
        {
            std::lock_guard Lock(Mutex);
            WriteArena->Emplace(Name, std::forward<TFunc>(Func));
        }
        Cv.notify_one();
    }

    void SubmitPendingCommands();
    void Flush();

    bool IsInRenderThread() const
    {
        return bRenderThreadIdValid.load(std::memory_order_acquire) &&
               std::this_thread::get_id() == RenderThreadId;
    }

    uint32 GetThreadIdHash() const { return ThreadIdHash.load(std::memory_order_relaxed); }

private:
    FRenderThread();
    ~FRenderThread();

    void ThreadMain();

    std::atomic<bool> bRunning{ false };
    std::atomic<bool> bStopping{ false };
    std::atomic<bool> bHasOwnerThread{ false };
    std::thread::id OwnerThreadId{};
    std::atomic<bool> bRenderThreadIdValid{ false };
    std::thread::id RenderThreadId{};
    std::atomic<uint32> ThreadIdHash{ 0 };
    std::thread Thread;
    std::mutex Mutex;
    std::condition_variable Cv;
    FRenderCommandArena Arenas[2];
    FRenderCommandArena* WriteArena = &Arenas[0];
    FRenderCommandArena* ReadArena  = &Arenas[1];
    std::unique_ptr<FRenderCommandArena> GameThreadStagingArena;
    TArray<std::unique_ptr<FRenderCommandArena>> PendingStagedArenas;
    TArray<std::unique_ptr<FRenderCommandArena>> FreeStagedArenas;
};

// Frame end sync keeps Game Thread leading Render Thread by at most MaxFramesInFlight (default 2)
class FFrameEndSync
{
public:
    explicit FFrameEndSync(uint32 InMaxFramesInFlight = 2);
    void Sync();

private:
    uint32 MaxFramesInFlight = 2;
    uint64 FrameCursor = 0;
    TArray<TSharedPtr<FRenderCommandFence>> FenceRing;
};

struct FRenderCommandEnqueuer
{
    const char* Name = "";

    explicit FRenderCommandEnqueuer(const char* InName) : Name(InName) {}

    template<typename TFunc>
    void operator()(TFunc&& Func) const
    {
        ::FRenderThread::Get().EnqueueCommand(Name, std::forward<TFunc>(Func));
    }
};

#define ENQUEUE_RENDER_COMMAND(TypeName) \
    ::FRenderCommandEnqueuer(#TypeName)
