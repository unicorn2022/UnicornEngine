#include "HAL/TaskGraph.h"
#include "Logging/LogMacros.h"

void FGraphEvent::Wait() const
{
    if (bCompleted.load(std::memory_order_acquire))
    {
        return;
    }
    std::unique_lock Lock(Mutex);
    Cv.wait(Lock, [this]() { return bCompleted.load(std::memory_order_acquire); });
}

bool FGraphEvent::IsComplete() const
{
    return bCompleted.load(std::memory_order_acquire);
}

void FGraphEvent::Signal()
{
    {
        std::lock_guard Lock(Mutex);
        bCompleted.store(true, std::memory_order_release);
    }
    Cv.notify_all();
}

FTaskGraph& FTaskGraph::Get()
{
    static FTaskGraph Instance;
    return Instance;
}

FTaskGraph::~FTaskGraph()
{
    Shutdown();
}

void FTaskGraph::Initialize(uint32 NumWorkerThreads)
{
    if (bInitialized.exchange(true))
    {
        return;
    }

    if (NumWorkerThreads == 0)
    {
        const uint32 HW = std::thread::hardware_concurrency();
        // Leave headroom for GameThread, RenderThread, and RHIThread
        NumWorkerThreads = HW > 4 ? (HW - 3) : 2;
    }

    bStopping.store(false, std::memory_order_release);
    Workers.reserve(NumWorkerThreads);
    for (uint32 i = 0; i < NumWorkerThreads; ++i)
    {
        Workers.emplace_back([this, i]() { WorkerLoop(i); });
    }

    UNICORN_LOG(LogCore, Display, "FTaskGraph 已启动，Worker 线程数: %u", NumWorkerThreads);
}

void FTaskGraph::Shutdown()
{
    if (!bInitialized.exchange(false))
    {
        return;
    }

    {
        std::lock_guard Lock(QueueMutex);
        bStopping.store(true, std::memory_order_release);
    }
    QueueCv.notify_all();

    for (std::thread& T : Workers)
    {
        if (T.joinable())
        {
            T.join();
        }
    }
    Workers.clear();
    UNICORN_LOG(LogCore, Display, "FTaskGraph 已安全关闭");
}

FGraphEventRef FTaskGraph::DispatchTask(std::function<void()> TaskFunc)
{
    FGraphEventRef Event = std::make_shared<FGraphEvent>();
    if (!bInitialized.load(std::memory_order_acquire))
    {
        TaskFunc();
        Event->Signal();
        return Event;
    }

    {
        std::lock_guard Lock(QueueMutex);
        TaskQueue.emplace(std::move(TaskFunc), Event);
    }
    QueueCv.notify_one();
    return Event;
}

void FTaskGraph::WaitForEvents(TSpan<const FGraphEventRef> Events)
{
    for (const FGraphEventRef& E : Events)
    {
        if (E)
        {
            E->Wait();
        }
    }
}

void FTaskGraph::WorkerLoop(uint32 WorkerIndex)
{
    const FString Name = "TaskWorker_" + std::to_string(WorkerIndex);
    SetCurrentThreadName(Name.c_str());

    while (true)
    {
        std::pair<std::function<void()>, FGraphEventRef> Item;
        {
            std::unique_lock Lock(QueueMutex);
            QueueCv.wait(Lock, [this]() {
                return bStopping.load(std::memory_order_acquire) || !TaskQueue.empty();
            });
            if (bStopping.load(std::memory_order_acquire) && TaskQueue.empty())
            {
                return;
            }
            Item = std::move(TaskQueue.front());
            TaskQueue.pop();
        }

        if (Item.first)
        {
            Item.first();
        }
        if (Item.second)
        {
            Item.second->Signal();
        }
    }
}
