#pragma once

#include "RHICommandList.h"
#include "Logging/LogMacros.h"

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

// Render Thread owner modeled after UE's RenderingThread
class FRenderThread
{
public:
    using FRenderCommandFunc = std::function<void(FRHICommandListImmediate&)>;

    static FRenderThread& Get();

    void Start();
    void Stop();
    bool IsRunning() const { return bRunning.load(std::memory_order_acquire); }

    void EnqueueCommand(const char* Name, FRenderCommandFunc Func);
    void Flush();

    uint32 GetThreadIdHash() const { return ThreadIdHash.load(std::memory_order_relaxed); }

private:
    FRenderThread() = default;
    ~FRenderThread();

    void ThreadMain();

    struct FQueuedCommand
    {
        const char* Name = "";
        FRenderCommandFunc Func;
    };

    std::atomic<bool> bRunning{ false };
    std::atomic<bool> bStopping{ false };
    std::atomic<uint32> ThreadIdHash{ 0 };
    std::thread Thread;
    std::mutex Mutex;
    std::condition_variable Cv;
    std::queue<FQueuedCommand> CommandQueue;
};

// Frame end sync keeps Game Thread leading Render Thread by at most 1 frame
class FFrameEndSync
{
public:
    void Sync();

private:
    TSharedPtr<FRenderCommandFence> PrevFrameFence;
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
