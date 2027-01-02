#pragma once

#include "CoreMinimal.h"
#include "UE59ExtendedGpuTypes.h"
#include <condition_variable>
#include <cstring>
#include <mutex>
#include <queue>
#include <thread>
#include <unordered_set>

// ============================================================================
// Self-Contained Byte-Exact RFC LZ4 Raw Block Codec for 128 KB Virtual Cluster Pages
// - Zero external ThirdParty dependencies
// - 16K 4-byte sequence hash table encoder + bounds-safe overlap-aware fast decoder
// ============================================================================
class FLZ4ClusterPageCodec
{
public:
    static uint32 ReadLE32(const uint8* P)
    {
        return static_cast<uint32>(P[0]) |
               (static_cast<uint32>(P[1]) << 8u) |
               (static_cast<uint32>(P[2]) << 16u) |
               (static_cast<uint32>(P[3]) << 24u);
    }

    static TArray<uint8> CompressBlock(const uint8* Src, size_t SrcSize)
    {
        TArray<uint8> Out;
        if (!Src || SrcSize == 0)
        {
            return Out;
        }
        Out.reserve(SrcSize + (SrcSize / 255u) + 32u);

        auto EmitLen = [&](size_t Rem)
        {
            while (Rem >= 255u)
            {
                Out.push_back(255u);
                Rem -= 255u;
            }
            Out.push_back(static_cast<uint8>(Rem));
        };

        if (SrcSize < 16u)
        {
            const uint8 Token = static_cast<uint8>(std::min<size_t>(SrcSize, 15u) << 4u);
            Out.push_back(Token);
            if (SrcSize >= 15u)
            {
                EmitLen(SrcSize - 15u);
            }
            Out.insert(Out.end(), Src, Src + SrcSize);
            return Out;
        }

        constexpr uint32 kHashBits = 14u;
        constexpr uint32 kHashSize = 1u << kHashBits;
        TArray<int32> HashTable(kHashSize, -1);

        auto Hash4 = [](uint32 V) -> uint32
        {
            return (V * 2654435761u) >> (32u - kHashBits);
        };

        size_t Anchor = 0;
        size_t Ip = 0;
        const size_t MatchLimit = SrcSize - 5u; // Keep last 5 bytes as literals per LZ4 block spec
        const size_t Mflimit = SrcSize - 12u;

        while (Ip <= Mflimit)
        {
            const uint32 Seq = ReadLE32(Src + Ip);
            const uint32 H = Hash4(Seq);
            const int32 Ref = HashTable[H];
            HashTable[H] = static_cast<int32>(Ip);

            if (Ref < 0 || (Ip - static_cast<size_t>(Ref)) > 65535u || ReadLE32(Src + Ref) != Seq)
            {
                Ip += 1u + ((Ip - Anchor) >> 5u);
                continue;
            }

            size_t MatchRef = static_cast<size_t>(Ref);
            while (Ip > Anchor && MatchRef > 0u && Src[Ip - 1u] == Src[MatchRef - 1u])
            {
                --Ip;
                --MatchRef;
            }

            const size_t LitLen = Ip - Anchor;
            size_t MatchLen = 4u;
            while ((Ip + MatchLen) < MatchLimit && Src[Ip + MatchLen] == Src[MatchRef + MatchLen])
            {
                ++MatchLen;
            }

            const size_t MLCode = MatchLen - 4u;
            const uint8 Token = static_cast<uint8>(
                (std::min<size_t>(LitLen, 15u) << 4u) | std::min<size_t>(MLCode, 15u));
            Out.push_back(Token);
            if (LitLen >= 15u)
            {
                EmitLen(LitLen - 15u);
            }
            if (LitLen > 0u)
            {
                Out.insert(Out.end(), Src + Anchor, Src + Anchor + LitLen);
            }

            const uint16 Offset = static_cast<uint16>(Ip - MatchRef);
            Out.push_back(static_cast<uint8>(Offset & 0xFFu));
            Out.push_back(static_cast<uint8>((Offset >> 8u) & 0xFFu));

            if (MLCode >= 15u)
            {
                EmitLen(MLCode - 15u);
            }

            Ip += MatchLen;
            Anchor = Ip;
            if (Ip <= Mflimit)
            {
                HashTable[Hash4(ReadLE32(Src + Ip - 2u))] = static_cast<int32>(Ip - 2u);
            }
        }

        const size_t LastLit = SrcSize - Anchor;
        const uint8 LastToken = static_cast<uint8>(std::min<size_t>(LastLit, 15u) << 4u);
        Out.push_back(LastToken);
        if (LastLit >= 15u)
        {
            EmitLen(LastLit - 15u);
        }
        if (LastLit > 0u)
        {
            Out.insert(Out.end(), Src + Anchor, Src + SrcSize);
        }
        return Out;
    }

    static bool DecompressBlock(
        const uint8* Src,
        size_t SrcSize,
        uint8* Dst,
        size_t ExpectedUncompressedSize)
    {
        if (ExpectedUncompressedSize == 0u)
        {
            return SrcSize == 0u;
        }
        if (!Src || !Dst || SrcSize == 0u)
        {
            return false;
        }

        size_t Ip = 0;
        size_t Op = 0;
        while (Ip < SrcSize)
        {
            const uint8 Token = Src[Ip++];
            size_t LitLen = static_cast<size_t>(Token >> 4u);
            if (LitLen == 15u)
            {
                uint8 S = 0u;
                do
                {
                    if (Ip >= SrcSize) return false;
                    S = Src[Ip++];
                    LitLen += S;
                } while (S == 255u);
            }

            if ((Ip + LitLen) > SrcSize || (Op + LitLen) > ExpectedUncompressedSize)
            {
                return false;
            }
            if (LitLen > 0u)
            {
                std::memcpy(Dst + Op, Src + Ip, LitLen);
                Ip += LitLen;
                Op += LitLen;
            }

            if (Ip == SrcSize)
            {
                break;
            }

            if ((Ip + 2u) > SrcSize)
            {
                return false;
            }
            const uint16 Offset = static_cast<uint16>(Src[Ip]) | (static_cast<uint16>(Src[Ip + 1u]) << 8u);
            Ip += 2u;
            if (Offset == 0u || Offset > Op)
            {
                return false;
            }

            size_t MatchLen = static_cast<size_t>(Token & 0x0Fu) + 4u;
            if ((Token & 0x0Fu) == 15u)
            {
                uint8 S = 0u;
                do
                {
                    if (Ip >= SrcSize) return false;
                    S = Src[Ip++];
                    MatchLen += S;
                } while (S == 255u);
            }

            if ((Op + MatchLen) > ExpectedUncompressedSize)
            {
                return false;
            }

            const size_t MatchSrc = Op - Offset;
            if (Offset >= MatchLen)
            {
                std::memcpy(Dst + Op, Dst + MatchSrc, MatchLen);
                Op += MatchLen;
            }
            else
            {
                for (size_t k = 0; k < MatchLen; ++k)
                {
                    Dst[Op + k] = Dst[MatchSrc + k];
                }
                Op += MatchLen;
            }
        }
        return Op == ExpectedUncompressedSize;
    }
};

struct FNaniteCompressedClusterPage
{
    uint32 VirtualPageIndex = 0;
    uint32 UncompressedSize = 0;
    uint32 ClusterOffset    = 0;
    uint32 ClusterCount     = 0;
    bool   bRootPinned      = false;
    TArray<uint8> CompressedPayload;
};

struct FNaniteDecodedPageUpload
{
    uint32 VirtualPageIndex = 0;
    uint32 PriorityKey      = 0;
    uint32 FrameIndex       = 0;
    TArray<uint8> DecompressedPayload;
};

// ============================================================================
// Multi-Threaded Background LZ4 Page Decompressor + Priority Queue Streamer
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
                if (Pages[R.VirtualPageIndex].CompressedPayload.empty()) continue;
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

            TArray<uint8> Decoded(PageCopy.UncompressedSize, 0u);
            const bool bOk = FLZ4ClusterPageCodec::DecompressBlock(
                PageCopy.CompressedPayload.data(),
                PageCopy.CompressedPayload.size(),
                Decoded.data(),
                PageCopy.UncompressedSize);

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
