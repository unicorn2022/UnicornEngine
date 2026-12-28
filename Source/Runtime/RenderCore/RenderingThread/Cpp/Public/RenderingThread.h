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

// Double-buffered Linear Arena command stream for zero per-command heap allocations on GameThread.
class FRenderCommandArena
{
public:
    static constexpr size_t DefaultCapacity = 256u * 1024u; // 256 KB

    explicit FRenderCommandArena(size_t InitialCapacity = DefaultCapacity)
        : Capacity(InitialCapacity), Storage(std::make_unique<uint8[]>(InitialCapacity))
    {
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

        size_t BaseOffset = AlignUp(WriteOffset, Align);
        if (BaseOffset + TotalSize > Capacity)
        {
            // Fallback heap-chained overflow node (rare, only for unusually large command bursts)
            auto* Overflow = new FOverflowNode();
            Overflow->Name = Name;
            Overflow->Func = std::forward<TFunc>(Func);
            if (!OverflowHead) OverflowHead = Overflow;
            else OverflowTail->Next = Overflow;
            OverflowTail = Overflow;
            ++CommandCount;
            return;
        }

        auto* Header = reinterpret_cast<FCommandHeader*>(Storage.get() + BaseOffset);
        Header->Name = Name;
        Header->PayloadOffset = static_cast<uint32>(PayloadOffset);
        Header->NextOffset = static_cast<uint32>(BaseOffset + TotalSize);
        Header->Invoke = [](void* Ptr, FRHICommandListImmediate& CmdList)
        {
            (*static_cast<TDecay*>(Ptr))(CmdList);
        };
        Header->Destroy = [](void* Ptr)
        {
            static_cast<TDecay*>(Ptr)->~TDecay();
        };

        void* PayloadPtr = Storage.get() + BaseOffset + PayloadOffset;
        new (PayloadPtr) TDecay(std::forward<TFunc>(Func));

        if (!FirstHeader) FirstHeader = Header;
        if (LastHeader) LastHeader->NextPtr = Header;
        Header->NextPtr = nullptr;
        LastHeader = Header;

        WriteOffset = BaseOffset + TotalSize;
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
        FirstHeader = nullptr;
        LastHeader = nullptr;
        WriteOffset = 0;

        for (FOverflowNode* Node = OverflowHead; Node != nullptr; )
        {
            FOverflowNode* Next = Node->Next;
            if (Node->Func) Node->Func(CmdList);
            delete Node;
            Node = Next;
        }
        OverflowHead = nullptr;
        OverflowTail = nullptr;
        CommandCount = 0;
    }

    void Reset()
    {
        for (FCommandHeader* H = FirstHeader; H != nullptr; H = H->NextPtr)
        {
            void* PayloadPtr = reinterpret_cast<uint8*>(H) + H->PayloadOffset;
            H->Destroy(PayloadPtr);
        }
        FirstHeader = nullptr;
        LastHeader = nullptr;
        WriteOffset = 0;

        for (FOverflowNode* Node = OverflowHead; Node != nullptr; )
        {
            FOverflowNode* Next = Node->Next;
            delete Node;
            Node = Next;
        }
        OverflowHead = nullptr;
        OverflowTail = nullptr;
        CommandCount = 0;
    }

    bool IsEmpty() const { return CommandCount == 0; }
    size_t GetBytesUsed() const { return WriteOffset; }
    uint32 GetCommandCount() const { return CommandCount; }

private:
    static size_t AlignUp(size_t Value, size_t Alignment)
    {
        return (Value + (Alignment - 1u)) & ~(Alignment - 1u);
    }

    struct FCommandHeader
    {
        const char* Name = "";
        uint32 PayloadOffset = 0;
        uint32 NextOffset = 0;
        FCommandHeader* NextPtr = nullptr;
        void (*Invoke)(void*, FRHICommandListImmediate&) = nullptr;
        void (*Destroy)(void*) = nullptr;
    };

    struct FOverflowNode
    {
        const char* Name = "";
        std::function<void(FRHICommandListImmediate&)> Func;
        FOverflowNode* Next = nullptr;
    };

    size_t Capacity = 0;
    std::unique_ptr<uint8[]> Storage;
    size_t WriteOffset = 0;
    FCommandHeader* FirstHeader = nullptr;
    FCommandHeader* LastHeader = nullptr;
    FOverflowNode* OverflowHead = nullptr;
    FOverflowNode* OverflowTail = nullptr;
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
        {
            std::lock_guard Lock(Mutex);
            WriteArena->Emplace(Name, std::forward<TFunc>(Func));
        }
        Cv.notify_one();
    }

    void Flush();

    uint32 GetThreadIdHash() const { return ThreadIdHash.load(std::memory_order_relaxed); }

private:
    FRenderThread();
    ~FRenderThread();

    void ThreadMain();

    std::atomic<bool> bRunning{ false };
    std::atomic<bool> bStopping{ false };
    std::atomic<uint32> ThreadIdHash{ 0 };
    std::thread Thread;
    std::mutex Mutex;
    std::condition_variable Cv;
    FRenderCommandArena Arenas[2];
    FRenderCommandArena* WriteArena = &Arenas[0];
    FRenderCommandArena* ReadArena  = &Arenas[1];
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
