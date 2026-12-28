#include "RenderingThread.h"

DEFINE_LOG_CATEGORY(LogRenderCore);

void FRenderCommandFence::BeginFence()
{
    bSignaled.store(false, std::memory_order_release);
    FRenderThread::Get().EnqueueCommand("FenceSignal", [this](FRHICommandListImmediate&) {
        Signal();
    });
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
    bStopping.store(false, std::memory_order_release);
    Thread = std::thread([this]() { ThreadMain(); });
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
    const uint32 IdHash = static_cast<uint32>(std::hash<std::thread::id>{}(std::this_thread::get_id()));
    ThreadIdHash.store(IdHash, std::memory_order_release);
    UNICORN_LOG(LogRenderCore, Display, "RenderThread 已启动 (Linear Arena 双缓冲, ThreadIdHash=%u)", IdHash);

    FRHICommandListImmediate RHICmdList;

    while (true)
    {
        {
            std::unique_lock Lock(Mutex);
            Cv.wait(Lock, [this]() {
                return bStopping.load(std::memory_order_acquire) || !WriteArena->IsEmpty();
            });
            if (bStopping.load(std::memory_order_acquire) && WriteArena->IsEmpty())
            {
                break;
            }
            // Swap write/read Linear Arenas under minimal pointer-swap lock
            std::swap(WriteArena, ReadArena);
        }

        ReadArena->ExecuteAndReset(RHICmdList);
    }

    UNICORN_LOG(LogRenderCore, Display, "RenderThread 已安全退出");
}

FFrameEndSync::FFrameEndSync(uint32 InMaxFramesInFlight)
    : MaxFramesInFlight(std::max(1u, InMaxFramesInFlight))
{
    FenceRing.resize(MaxFramesInFlight);
}

void FFrameEndSync::Sync()
{
    const size_t Slot = static_cast<size_t>(FrameCursor % MaxFramesInFlight);
    if (FenceRing[Slot])
    {
        FenceRing[Slot]->Wait();
    }
    FenceRing[Slot] = std::make_shared<FRenderCommandFence>();
    FenceRing[Slot]->BeginFence();
    ++FrameCursor;
}
