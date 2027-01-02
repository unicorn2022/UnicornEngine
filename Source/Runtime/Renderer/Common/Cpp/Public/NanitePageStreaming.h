#pragma once

#include "CoreMinimal.h"
#include "LZ4ClusterPageCodec.h"
#include "UE59ExtendedGpuTypes.h"
#include <condition_variable>
#include <cstring>
#include <mutex>
#include <queue>
#include <thread>
#include <unordered_set>

struct FNaniteCompressedClusterPage
{
    uint32 VirtualPageIndex = 0;
    uint32 UncompressedSize = 0;
    uint32 ClusterOffset    = 0;
    uint32 ClusterCount     = 0;
    bool   bRootPinned      = false;
    TArray<uint8> CompressedPayload; // Empty when lazy-streamed directly from disk .uasset via pread()!
    FString ArchiveFilePath;         // Path to cooked .uasset containing persistent 128 KB LZ4 page blocks
    uint64  ArchiveByteOffset     = 0;
    uint32  ArchiveCompressedSize = 0;

    bool HasValidSource() const
    {
        return !CompressedPayload.empty() || (!ArchiveFilePath.empty() && ArchiveCompressedSize > 0u);
    }
};

struct FNaniteDecodedPageUpload
{
    uint32 VirtualPageIndex = 0;
    uint32 PriorityKey      = 0;
    uint32 FrameIndex       = 0;
    TArray<uint8> DecompressedPayload;
};

// ============================================================================
// Multi-Threaded Background pread() + LZ4 Page Decompressor + Priority Streamer
// ============================================================================
class FNaniteAsyncPageStreamer
{
public:
    static constexpr uint32 kStagingRingSlots = 8u; // 8 x 128 KB = 1 MB Ring Staging Upload Queue

    FNaniteAsyncPageStreamer() = default;
    ~FNaniteAsyncPageStreamer() { Stop(); }

    void Start(TArray<FNaniteCompressedClusterPage> InPages, uint32 NumWorkers = 2u)
    {
        Stop();
        {
            std::lock_guard<std::mutex> Lock(Mutex);
            Pages = std::move(InPages);
            bStopRequested = false;
            ActiveWorkers = 0u;
            InFlightPages.clear();
            while (!PendingHeap.empty()) PendingHeap.pop();
            CompletedUploads.clear();
        }
        const uint32 WorkerCnt = std::clamp(NumWorkers, 1u, 4u);
        Workers.reserve(WorkerCnt);
        for (uint32 w = 0; w < WorkerCnt; ++w)
        {
            Workers.emplace_back([this]() { WorkerLoop(); });
        }
    }

    void Stop()
    {
        {
            std::lock_guard<std::mutex> Lock(Mutex);
            bStopRequested = true;
        }
        WorkCV.notify_all();
        for (auto& T : Workers)
        {
            if (T.joinable()) T.join();
        }
        Workers.clear();
        std::lock_guard<std::mutex> Lock(Mutex);
        InFlightPages.clear();
        while (!PendingHeap.empty()) PendingHeap.pop();
        CompletedUploads.clear();
    }

    bool IsRunning() const
    {
        std::lock_guard<std::mutex> Lock(Mutex);
        return !Workers.empty() && !bStopRequested;
    }

    uint32 EnqueueFaultRequests(const FNanitePageFaultRequestGPU* Requests, uint32 Count)
    {
        if (!Requests || Count == 0u) return 0u;
        uint32 Enqueued = 0u;
        {
            std::lock_guard<std::mutex> Lock(Mutex);
            if (Workers.empty() || bStopRequested) return 0u;
            for (uint32 i = 0; i < Count; ++i)
            {
                const auto& R = Requests[i];
                if (R.VirtualPageIndex >= Pages.size()) continue;
                if (!Pages[R.VirtualPageIndex].HasValidSource()) continue;
                if (InFlightPages.find(R.VirtualPageIndex) != InFlightPages.end()) continue;
                InFlightPages.insert(R.VirtualPageIndex);
                PendingHeap.push({ R.VirtualPageIndex, R.PriorityKey, R.FrameIndex, NextSequence++ });
                ++Enqueued;
            }
        }
        if (Enqueued > 0u)
        {
            WorkCV.notify_all();
        }
        return Enqueued;
    }

    uint32 PopCompletedUploads(uint32 MaxUploads, TArray<FNaniteDecodedPageUpload>& OutReady)
    {
        OutReady.clear();
        if (MaxUploads == 0u) return 0u;
        std::lock_guard<std::mutex> Lock(Mutex);
        const uint32 Take = std::min<uint32>(MaxUploads, static_cast<uint32>(CompletedUploads.size()));
        OutReady.reserve(Take);
        for (uint32 i = 0; i < Take; ++i)
        {
            InFlightPages.erase(CompletedUploads[i].VirtualPageIndex);
            OutReady.push_back(std::move(CompletedUploads[i]));
        }
        CompletedUploads.erase(CompletedUploads.begin(), CompletedUploads.begin() + Take);
        return Take;
    }

    void WaitUntilIdleForTests()
    {
        std::unique_lock<std::mutex> Lock(Mutex);
        IdleCV.wait(Lock, [this]() { return PendingHeap.empty() && ActiveWorkers == 0u; });
    }

    uint64 GetTotalCompressedBytes() const
    {
        std::lock_guard<std::mutex> Lock(Mutex);
        uint64 Sum = 0;
        for (const auto& P : Pages)
        {
            Sum += !P.CompressedPayload.empty() ? P.CompressedPayload.size() : P.ArchiveCompressedSize;
        }
        return Sum;
    }

    uint64 GetResidentCompressedHostRAMBytes() const
    {
        std::lock_guard<std::mutex> Lock(Mutex);
        uint64 Sum = 0;
        for (const auto& P : Pages) Sum += P.CompressedPayload.size();
        return Sum;
    }

    uint64 GetTotalUncompressedBytes() const
    {
        std::lock_guard<std::mutex> Lock(Mutex);
        uint64 Sum = 0;
        for (const auto& P : Pages) Sum += P.UncompressedSize;
        return Sum;
    }

private:
    struct FQueuedJob
    {
        uint32 VirtualPageIndex = 0;
        uint32 PriorityKey      = 0;
        uint32 FrameIndex       = 0;
        uint64 Sequence         = 0;

        bool operator<(const FQueuedJob& Other) const
        {
            if (PriorityKey != Other.PriorityKey)
            {
                return PriorityKey < Other.PriorityKey;
            }
            return Sequence > Other.Sequence;
        }
    };

    void WorkerLoop()
    {
        while (true)
        {
            FQueuedJob Job{};
            FNaniteCompressedClusterPage PageCopy;
            {
                std::unique_lock<std::mutex> Lock(Mutex);
                WorkCV.wait(Lock, [this]() { return bStopRequested || !PendingHeap.empty(); });
                if (bStopRequested && PendingHeap.empty())
                {
                    return;
                }
                Job = PendingHeap.top();
                PendingHeap.pop();
                PageCopy = Pages[Job.VirtualPageIndex];
                ++ActiveWorkers;
            }

            TArray<uint8> DiskCompressedBuf;
            const uint8* CompPtr = PageCopy.CompressedPayload.data();
            size_t CompSize      = PageCopy.CompressedPayload.size();
            bool bSourceReady    = !PageCopy.CompressedPayload.empty();

            if (!bSourceReady && !PageCopy.ArchiveFilePath.empty() && PageCopy.ArchiveCompressedSize > 0u)
            {
                bSourceReady = FLZ4ClusterPageCodec::PReadFileSlice(
                    PageCopy.ArchiveFilePath,
                    PageCopy.ArchiveByteOffset,
                    PageCopy.ArchiveCompressedSize,
                    DiskCompressedBuf);
                CompPtr  = DiskCompressedBuf.data();
                CompSize = DiskCompressedBuf.size();
            }

            TArray<uint8> Decoded;
            bool bOk = false;
            if (bSourceReady && PageCopy.UncompressedSize > 0u)
            {
                Decoded.assign(PageCopy.UncompressedSize, 0u);
                bOk = FLZ4ClusterPageCodec::DecompressBlock(
                    CompPtr, CompSize, Decoded.data(), PageCopy.UncompressedSize);
            }

            {
                std::lock_guard<std::mutex> Lock(Mutex);
                if (bOk)
                {
                    FNaniteDecodedPageUpload Done;
                    Done.VirtualPageIndex    = Job.VirtualPageIndex;
                    Done.PriorityKey         = Job.PriorityKey;
                    Done.FrameIndex          = Job.FrameIndex;
                    Done.DecompressedPayload = std::move(Decoded);
                    CompletedUploads.push_back(std::move(Done));
                }
                else
                {
                    InFlightPages.erase(Job.VirtualPageIndex);
                }
                --ActiveWorkers;
                if (PendingHeap.empty() && ActiveWorkers == 0u)
                {
                    IdleCV.notify_all();
                }
            }
        }
    }

    mutable std::mutex Mutex;
    std::condition_variable WorkCV;
    std::condition_variable IdleCV;
    TArray<std::thread> Workers;
    TArray<FNaniteCompressedClusterPage> Pages;
    std::priority_queue<FQueuedJob> PendingHeap;
    std::unordered_set<uint32> InFlightPages;
    TArray<FNaniteDecodedPageUpload> CompletedUploads;
    uint64 NextSequence = 0;
    uint32 ActiveWorkers = 0;
    bool bStopRequested = false;
};
