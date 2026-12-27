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

void FRenderThread::EnqueueCommand(const char* Name, FRenderCommandFunc Func)
{
    if (!bRunning.load(std::memory_order_acquire))
    {
        FRHICommandListImmediate Imm;
        Func(Imm);
        return;
    }
    {
        std::lock_guard Lock(Mutex);
        CommandQueue.push({ Name, std::move(Func) });
    }
    Cv.notify_one();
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
    UNICORN_LOG(LogRenderCore, Display, "RenderThread 已启动 (ThreadIdHash=%u)", IdHash);

    FRHICommandListImmediate RHICmdList;

    while (true)
    {
        FQueuedCommand Cmd;
        {
            std::unique_lock Lock(Mutex);
            Cv.wait(Lock, [this]() {
                return bStopping.load(std::memory_order_acquire) || !CommandQueue.empty();
            });
            if (bStopping.load(std::memory_order_acquire) && CommandQueue.empty())
            {
                break;
            }
            Cmd = std::move(CommandQueue.front());
            CommandQueue.pop();
        }

        if (Cmd.Func)
        {
            Cmd.Func(RHICmdList);
        }
    }

    UNICORN_LOG(LogRenderCore, Display, "RenderThread 已安全退出");
}

void FFrameEndSync::Sync()
{
    if (PrevFrameFence)
    {
        PrevFrameFence->Wait();
    }
    PrevFrameFence = std::make_shared<FRenderCommandFence>();
    PrevFrameFence->BeginFence();
}
