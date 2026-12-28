#pragma once

#include "CoreMinimal.h"

class FGraphEvent
{
public:
    void Wait() const;
    bool IsComplete() const;

private:
    friend class FTaskGraph;
    void Signal();

    mutable std::mutex Mutex;
    mutable std::condition_variable Cv;
    std::atomic<bool> bCompleted{ false };
};

using FGraphEventRef = TSharedPtr<FGraphEvent>;

// Lightweight worker thread pool modeled after UE's FTaskGraph
class FTaskGraph
{
public:
    static FTaskGraph& Get();

    void Initialize(uint32 NumWorkerThreads = 0);
    void Shutdown();

    FGraphEventRef DispatchTask(std::function<void()> TaskFunc);
    void WaitForEvents(TSpan<const FGraphEventRef> Events);
    void ParallelFor(uint32 Count, const std::function<void(uint32)>& Body);

    uint32 GetNumWorkers() const { return static_cast<uint32>(Workers.size()); }
    bool IsInitialized() const { return bInitialized; }

private:
    FTaskGraph() = default;
    ~FTaskGraph();

    void WorkerLoop(uint32 WorkerIndex);

    std::atomic<bool> bInitialized{ false };
    std::atomic<bool> bStopping{ false };
    TArray<std::thread> Workers;
    std::queue<std::pair<std::function<void()>, FGraphEventRef>> TaskQueue;
    std::mutex QueueMutex;
    std::condition_variable QueueCv;
};
