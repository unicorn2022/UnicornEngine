#include "RenderingThread.h"

DEFINE_LOG_CATEGORY(LogRenderCore);

void FRenderCommandFence::BeginFence()
{
    bSignaled.store(false, std::memory_order_release);
    FRenderThread::Get().EnqueueCommand("FenceSignal", [this](FRHICommandListImmediate&) {
        Signal();
    });
    FRenderThread::Get().SubmitPendingCommands();
}

void FRenderCommandFence::Wait() const
{
    if (bSignaled.load(std::memory_order_acquire))
    {
        return;
    }
    std::unique_lock Lock(Mutex);
    Cv.wait(Lock, [this]() { return bSignaled.load(std::memory_order_acquire); });
}

bool FRenderCommandFence::IsComplete() const
{
    return bSignaled.load(std::memory_order_acquire);
}

void FRenderCommandFence::Signal()
{
    {
        std::lock_guard Lock(Mutex);
        bSignaled.store(true, std::memory_order_release);
    }
    Cv.notify_all();
}

FRenderThread::FRenderThread()
    : WriteArena(&Arenas[0]), ReadArena(&Arenas[1])
{
    GameThreadStagingArena = std::make_unique<FRenderCommandArena>();
}

FRenderThread& FRenderThread::Get()
{
    static FRenderThread Instance;
    return Instance;
}

FRenderThread::~FRenderThread()
{
    Stop();
}

void FRenderThread::Start()
{
    if (bRunning.exchange(true))
    {
        return;
    }
    OwnerThreadId = std::this_thread::get_id();
    bHasOwnerThread.store(true, std::memory_order_release);
    bStopping.store(false, std::memory_order_release);
    Thread = std::thread([this]() { ThreadMain(); });
}

void FRenderThread::SubmitPendingCommands()
{
    if (!bRunning.load(std::memory_order_acquire))
    {
        return;
    }
    if (!bHasOwnerThread.load(std::memory_order_acquire) || std::this_thread::get_id() != OwnerThreadId)
    {
        return;
    }
    if (!GameThreadStagingArena || GameThreadStagingArena->IsEmpty())
    {
        return;
    }
    {
        std::lock_guard Lock(Mutex);
        PendingStagedArenas.push_back(std::move(GameThreadStagingArena));
        if (!FreeStagedArenas.empty())
        {
            GameThreadStagingArena = std::move(FreeStagedArenas.back());
            FreeStagedArenas.pop_back();
        }
        else
        {
            GameThreadStagingArena = std::make_unique<FRenderCommandArena>();
        }
    }
    Cv.notify_one();
}

void FRenderThread::Stop()
{
    if (!bRunning.load(std::memory_order_acquire))
    {
        return;
    }
    Flush();
    {
        std::lock_guard Lock(Mutex);
        bStopping.store(true, std::memory_order_release);
    }
    Cv.notify_all();
    if (Thread.joinable())
    {
        Thread.join();
    }
    bRunning.store(false, std::memory_order_release);
    bRenderThreadIdValid.store(false, std::memory_order_release);
}

void FRenderThread::Flush()
{
    if (!bRunning.load(std::memory_order_acquire))
    {
        return;
    }
    FRenderCommandFence Fence;
    Fence.BeginFence();
    Fence.Wait();
}

void FRenderThread::ThreadMain()
{
    SetCurrentThreadName("RenderThread");
    RenderThreadId = std::this_thread::get_id();
    bRenderThreadIdValid.store(true, std::memory_order_release);
    const uint32 IdHash = static_cast<uint32>(std::hash<std::thread::id>{}(RenderThreadId));
    ThreadIdHash.store(IdHash, std::memory_order_release);
    UNICORN_LOG(LogRenderCore, Display, "RenderThread 已启动 (Linear Arena 双缓冲, ThreadIdHash=%u)", IdHash);

    FRHICommandListImmediate RHICmdList;

    while (true)
    {
        TArray<std::unique_ptr<FRenderCommandArena>> LocalStaged;
        bool bHasWrite = false;
        {
            std::unique_lock Lock(Mutex);
            Cv.wait(Lock, [this]() {
                return bStopping.load(std::memory_order_acquire) || !WriteArena->IsEmpty() || !PendingStagedArenas.empty();
            });
            if (bStopping.load(std::memory_order_acquire) && WriteArena->IsEmpty() && PendingStagedArenas.empty())
            {
                break;
            }
            if (!PendingStagedArenas.empty())
            {
                LocalStaged.swap(PendingStagedArenas);
            }
            if (!WriteArena->IsEmpty())
            {
                // Swap write/read Linear Arenas under minimal pointer-swap lock
                std::swap(WriteArena, ReadArena);
                bHasWrite = true;
            }
        }

        for (auto& Staged : LocalStaged)
        {
            if (Staged && !Staged->IsEmpty())
            {
                Staged->ExecuteAndReset(RHICmdList);
            }
        }
        if (!LocalStaged.empty())
        {
            std::lock_guard Lock(Mutex);
            for (auto& Staged : LocalStaged)
            {
                FreeStagedArenas.push_back(std::move(Staged));
            }
        }
        if (bHasWrite)
        {
            ReadArena->ExecuteAndReset(RHICmdList);
        }
    }

    UNICORN_LOG(LogRenderCore, Display, "RenderThread 已安全退出");
}

FFrameEndSync::FFrameEndSync(uint32 InMaxFramesInFlight)
    : MaxFramesInFlight(std::max(1u, InMaxFramesInFlight))
{
    FenceRing.resize(MaxFramesInFlight);
    for (uint32 i = 0; i < MaxFramesInFlight; ++i)
    {
        FenceRing[i] = std::make_shared<FRenderCommandFence>();
    }
}

void FFrameEndSync::Sync()
{
    const size_t Slot = static_cast<size_t>(FrameCursor % MaxFramesInFlight);
    if (FrameCursor >= MaxFramesInFlight && FenceRing[Slot])
    {
        FenceRing[Slot]->Wait();
    }
    FenceRing[Slot]->BeginFence();
    ++FrameCursor;
}
