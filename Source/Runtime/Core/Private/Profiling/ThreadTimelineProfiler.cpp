#include "Profiling/ThreadTimelineProfiler.h"

#include <algorithm>
#include <cstring>

#ifdef _WIN32
#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#include <windows.h>
#elif defined(__linux__)
#include <time.h>
#endif

namespace
{
    void CopyEventName(char (&Dst)[48], const char* Src)
    {
        if (!Src)
        {
            Dst[0] = '\0';
            return;
        }
        std::strncpy(Dst, Src, sizeof(Dst) - 1);
        Dst[sizeof(Dst) - 1] = '\0';
    }
}

FThreadTimelineProfiler::FThreadTimelineProfiler()
    : EpochTime(std::chrono::steady_clock::now())
{
#ifdef _WIN32
    LARGE_INTEGER Freq{}, Now{};
    QueryPerformanceFrequency(&Freq);
    QueryPerformanceCounter(&Now);
    QpcFreq = (Freq.QuadPart > 0) ? Freq.QuadPart : 1;
    EpochQpc = Now.QuadPart;
#elif defined(__linux__)
    struct timespec Ts{};
    if (clock_gettime(CLOCK_MONOTONIC_RAW, &Ts) == 0)
    {
        EpochMonotonicRawNs = static_cast<uint64>(Ts.tv_sec) * 1000000000ULL + static_cast<uint64>(Ts.tv_nsec);
    }
#endif
}

FThreadTimelineProfiler& FThreadTimelineProfiler::Get()
{
    static FThreadTimelineProfiler Instance;
    return Instance;
}

uint64 FThreadTimelineProfiler::QpcToUs(uint64 QpcTicks) const
{
#ifdef _WIN32
    const int64 Delta = static_cast<int64>(QpcTicks) - EpochQpc;
    if (Delta <= 0) return 0;
    return static_cast<uint64>((static_cast<long double>(Delta) * 1000000.0L) / static_cast<long double>(QpcFreq));
#elif defined(__linux__)
    if (QpcTicks <= EpochMonotonicRawNs) return 0;
    return (QpcTicks - EpochMonotonicRawNs) / 1000ULL;
#else
    (void)QpcTicks;
    return NowUs();
#endif
}

uint64 FThreadTimelineProfiler::NowUs() const
{
#ifdef _WIN32
    LARGE_INTEGER Now{};
    QueryPerformanceCounter(&Now);
    return QpcToUs(static_cast<uint64>(Now.QuadPart));
#elif defined(__linux__)
    struct timespec Ts{};
    if (clock_gettime(CLOCK_MONOTONIC_RAW, &Ts) == 0)
    {
        const uint64 RawNs = static_cast<uint64>(Ts.tv_sec) * 1000000000ULL + static_cast<uint64>(Ts.tv_nsec);
        return QpcToUs(RawNs);
    }
    const auto Now = std::chrono::steady_clock::now();
    return static_cast<uint64>(
        std::chrono::duration_cast<std::chrono::microseconds>(Now - EpochTime).count());
#else
    const auto Now = std::chrono::steady_clock::now();
    return static_cast<uint64>(
        std::chrono::duration_cast<std::chrono::microseconds>(Now - EpochTime).count());
#endif
}

void FThreadTimelineProfiler::Reset()
{
    std::lock_guard Lock(Mutex);
    for (auto& B : Buckets)
    {
        B.bValid       = false;
        B.FrameIndex   = 0;
        B.FrameStartUs = 0;
        B.SpanCount    = 0;
    }
    LatestFrameIndex = 0;
    bHasFrames       = false;
}

FThreadTimelineProfiler::FFrameBucket& FThreadTimelineProfiler::FindOrCreateBucketLocked(uint64 FrameIndex)
{
    const uint32 Slot = static_cast<uint32>(FrameIndex % MaxFrames);
    FFrameBucket& B = Buckets[Slot];
    if (!B.bValid || B.FrameIndex != FrameIndex)
    {
        B.bValid       = true;
        B.FrameIndex   = FrameIndex;
        B.FrameStartUs = 0;
        B.SpanCount    = 0;
    }
    if (!bHasFrames || FrameIndex > LatestFrameIndex)
    {
        LatestFrameIndex = FrameIndex;
        bHasFrames       = true;
    }
    return B;
}

void FThreadTimelineProfiler::BeginFrame(uint64 FrameIndex)
{
    if (!IsEnabled())
    {
        return;
    }
    const uint64 T = NowUs();
    std::lock_guard Lock(Mutex);
    FFrameBucket& B = FindOrCreateBucketLocked(FrameIndex);
    if (B.FrameStartUs == 0)
    {
        B.FrameStartUs = T;
    }
}

void FThreadTimelineProfiler::RecordSpan(const FThreadSpanEvent& Event)
{
    if (!IsEnabled())
    {
        return;
    }
    std::lock_guard Lock(Mutex);
    FFrameBucket& B = FindOrCreateBucketLocked(Event.FrameIndex);
    if (B.FrameStartUs == 0 || Event.StartUs < B.FrameStartUs)
    {
        B.FrameStartUs = Event.StartUs;
    }
    if (B.SpanCount < MaxSpansPerFrame)
    {
        B.Spans[B.SpanCount++] = Event;
    }
}

void FThreadTimelineProfiler::CaptureRecentFrames(
    uint32 MaxCaptureFrames,
    TArray<FFrameTimelineSnapshot>& OutFrames,
    FPipelineSummaryMetrics& OutSummary) const
{
    OutFrames.clear();
    OutSummary = FPipelineSummaryMetrics{};

    std::lock_guard Lock(Mutex);
    if (!bHasFrames)
    {
        return;
    }

    // Collect all valid buckets sorted ascending by FrameIndex
    TArray<const FFrameBucket*> Valid;
    Valid.reserve(MaxFrames);
    for (const auto& B : Buckets)
    {
        if (B.bValid && B.SpanCount > 0)
        {
            Valid.push_back(&B);
        }
    }
    if (Valid.empty())
    {
        return;
    }

    std::sort(Valid.begin(), Valid.end(), [](const FFrameBucket* A, const FFrameBucket* B)
    {
        return A->FrameIndex < B->FrameIndex;
    });

    // Output the most recent MaxCaptureFrames frames so both RHI-completed frames (N-2/N-1/N)
    // and concurrently executing GT/RT frames (N+1..N+k) are available for the wall-clock window.
    const size_t OutCount = std::min<size_t>(Valid.size(), MaxCaptureFrames);
    const size_t StartIdx = Valid.size() - OutCount;
    OutFrames.reserve(OutCount);
    for (size_t i = StartIdx; i < Valid.size(); ++i)
    {
        const FFrameBucket* B = Valid[i];
        FFrameTimelineSnapshot Snap;
        Snap.FrameIndex   = B->FrameIndex;
        Snap.FrameStartUs = B->FrameStartUs;
        Snap.Spans.assign(B->Spans, B->Spans + B->SpanCount);
        OutFrames.push_back(std::move(Snap));
    }

    // Rolling metrics over up to 64 recent completed frames
    const size_t MetricWindow = std::min<size_t>(Valid.size(), 64);
    const size_t MStart = Valid.size() - MetricWindow;

    double SumGT = 0.0, SumRT = 0.0, SumRHI = 0.0, SumGPU = 0.0;
    uint32 CntGT = 0, CntRT = 0, CntRHI = 0, CntGPU = 0;

    double SumFrameDeltaMs = 0.0;
    uint32 CntFrameDelta   = 0;

    for (size_t i = MStart; i < Valid.size(); ++i)
    {
        const FFrameBucket* B = Valid[i];

        double FrameGT = 0.0, FrameRT = 0.0, FrameRHI = 0.0, FrameGPU = 0.0;
        bool HasGT = false, HasRT = false, HasRHI = false, HasGPU = false;

        for (uint32 s = 0; s < B->SpanCount; ++s)
        {
            const FThreadSpanEvent& Ev = B->Spans[s];
            if (Ev.Depth == 0)
            {
                const double DurMs = Ev.GetDurationMs();
                switch (Ev.Lane)
                {
                case EThreadLane::GameThread:   FrameGT  = DurMs; HasGT  = true; break;
                case EThreadLane::RenderThread: FrameRT  = DurMs; HasRT  = true; break;
                case EThreadLane::RHIThread:    FrameRHI = DurMs; HasRHI = true; break;
                case EThreadLane::GPUQueue:     FrameGPU = DurMs; HasGPU = true; break;
                default: break;
                }
            }
        }

        // Fallback: if no Depth==0 outer span exists, sum non-SyncWait Depth==1 spans per lane
        if (!HasGT || !HasRT || !HasRHI || !HasGPU)
        {
            double SubGT = 0.0, SubRT = 0.0, SubRHI = 0.0, SubGPU = 0.0;
            bool SGT = false, SRT = false, SRHI = false, SGPU = false;
            for (uint32 s = 0; s < B->SpanCount; ++s)
            {
                const FThreadSpanEvent& Ev = B->Spans[s];
                if (Ev.Depth != 1 || Ev.Category == ESpanCategory::SyncWait)
                    continue;
                const double DurMs = Ev.GetDurationMs();
                switch (Ev.Lane)
                {
                case EThreadLane::GameThread:   SubGT  += DurMs; SGT  = true; break;
                case EThreadLane::RenderThread: SubRT  += DurMs; SRT  = true; break;
                case EThreadLane::RHIThread:    SubRHI += DurMs; SRHI = true; break;
                case EThreadLane::GPUQueue:     SubGPU += DurMs; SGPU = true; break;
                default: break;
                }
            }
            if (!HasGT  && SGT)  { FrameGT  = SubGT;  HasGT  = true; }
            if (!HasRT  && SRT)  { FrameRT  = SubRT;  HasRT  = true; }
            if (!HasRHI && SRHI) { FrameRHI = SubRHI; HasRHI = true; }
            if (!HasGPU && SGPU) { FrameGPU = SubGPU; HasGPU = true; }
        }

        if (HasGT)  { SumGT  += FrameGT;  ++CntGT;  }
        if (HasRT)  { SumRT  += FrameRT;  ++CntRT;  }
        if (HasRHI) { SumRHI += FrameRHI; ++CntRHI; }
        if (HasGPU) { SumGPU += FrameGPU; ++CntGPU; }

        if (i > MStart)
        {
            const FFrameBucket* Prev = Valid[i - 1];
            if (B->FrameIndex == Prev->FrameIndex + 1 && B->FrameStartUs > Prev->FrameStartUs)
            {
                const double DeltaMs = static_cast<double>(B->FrameStartUs - Prev->FrameStartUs) * 0.001;
                if (DeltaMs > 0.1 && DeltaMs < 500.0)
                {
                    SumFrameDeltaMs += DeltaMs;
                    ++CntFrameDelta;
                }
            }
        }
    }

    OutSummary.AvgGTMs  = CntGT  > 0 ? static_cast<float>(SumGT  / CntGT)  : 0.0f;
    OutSummary.AvgRTMs  = CntRT  > 0 ? static_cast<float>(SumRT  / CntRT)  : 0.0f;
    OutSummary.AvgRHIMs = CntRHI > 0 ? static_cast<float>(SumRHI / CntRHI) : 0.0f;
    OutSummary.AvgGPUMs = CntGPU > 0 ? static_cast<float>(SumGPU / CntGPU) : 0.0f;

    OutSummary.SerialSumMs = OutSummary.AvgGTMs + OutSummary.AvgRTMs + OutSummary.AvgRHIMs + OutSummary.AvgGPUMs;

    const float MaxLaneMs = std::max({ OutSummary.AvgGTMs, OutSummary.AvgRTMs, OutSummary.AvgRHIMs, 0.01f });
    if (CntFrameDelta > 0)
    {
        OutSummary.ActualFrameMs = static_cast<float>(SumFrameDeltaMs / CntFrameDelta);
    }
    else
    {
        OutSummary.ActualFrameMs = std::max(MaxLaneMs, OutSummary.AvgGPUMs);
    }

    OutSummary.HiddenMs = std::max(0.0f, OutSummary.SerialSumMs - OutSummary.ActualFrameMs);
    OutSummary.HiddenRatioPct = (OutSummary.SerialSumMs > 1e-4f)
        ? (OutSummary.HiddenMs / OutSummary.SerialSumMs) * 100.0f
        : 0.0f;
    OutSummary.Speedup = (OutSummary.ActualFrameMs > 1e-4f)
        ? (OutSummary.SerialSumMs / OutSummary.ActualFrameMs)
        : 1.0f;

    // Determine bottleneck lane
    float BestMs = OutSummary.AvgGTMs;
    EThreadLane BestLane = EThreadLane::GameThread;
    if (OutSummary.AvgRTMs > BestMs)  { BestMs = OutSummary.AvgRTMs;  BestLane = EThreadLane::RenderThread; }
    if (OutSummary.AvgRHIMs > BestMs) { BestMs = OutSummary.AvgRHIMs; BestLane = EThreadLane::RHIThread; }
    if (OutSummary.AvgGPUMs > BestMs) { BestMs = OutSummary.AvgGPUMs; BestLane = EThreadLane::GPUQueue; }
    OutSummary.BottleneckLane = BestLane;
}

const char* FThreadTimelineProfiler::GetLaneName(EThreadLane Lane)
{
    switch (Lane)
    {
    case EThreadLane::GameThread:   return "GameThread";
    case EThreadLane::RenderThread: return "RenderThread";
    case EThreadLane::RHIThread:    return "RHIThread";
    case EThreadLane::GPUQueue:
        return FThreadTimelineProfiler::Get().IsGpuLaneCalibrated()
            ? "GPU (Vulkan 硬件校准)"
            : "GPU (上一完成帧相对耗时分布)";
    default:                        return "Unknown";
    }
}

const char* FThreadTimelineProfiler::GetCategoryName(ESpanCategory Category)
{
    switch (Category)
    {
    case ESpanCategory::InputLogic:          return "输入/逻辑更新";
    case ESpanCategory::SceneSync:           return "场景同步";
    case ESpanCategory::EditorUI:            return "编辑器 UI";
    case ESpanCategory::VisibilityCull:      return "可见性剔除";
    case ESpanCategory::RDGBuildCompile:     return "RDG 构建/编译";
    case ESpanCategory::CommandRecordReplay: return "命令录制/翻译";
    case ESpanCategory::ResourceTransfer:    return "资源传输";
    case ESpanCategory::DrawCompute:         return "实际绘制/计算";
    case ESpanCategory::LightingGI:          return "光照/GI";
    case ESpanCategory::PostProcess:         return "后处理";
    case ESpanCategory::SubmitPresent:       return "提交/呈现";
    case ESpanCategory::SyncWait:            return "同步等待";
    default:                                 return "其他";
    }
}

FScopedThreadTimelineSpan::FScopedThreadTimelineSpan(
    uint64 InFrameIndex,
    EThreadLane InLane,
    ESpanCategory InCategory,
    const char* InName,
    uint8 InDepth)
{
    if (!FThreadTimelineProfiler::Get().IsEnabled())
    {
        bFinished = true;
        return;
    }
    Event.FrameIndex  = InFrameIndex;
    Event.Lane        = InLane;
    Event.Category    = InCategory;
    Event.PayloadType = ESpanPayloadType::None;
    Event.Depth       = InDepth;
    Event.StartUs     = FThreadTimelineProfiler::Get().NowUs();
    Event.EndUs       = Event.StartUs;
    CopyEventName(Event.Name, InName);
}

FScopedThreadTimelineSpan::~FScopedThreadTimelineSpan()
{
    Finish();
}

void FScopedThreadTimelineSpan::SetTransferStats(const FTransferStats& Stats)
{
    Event.PayloadType      = ESpanPayloadType::Transfer;
    Event.Payload.Transfer = Stats;
}

void FScopedThreadTimelineSpan::SetDrawStats(const FDrawStats& Stats)
{
    Event.PayloadType  = ESpanPayloadType::Draw;
    Event.Payload.Draw = Stats;
}

void FScopedThreadTimelineSpan::SetRDGStats(const FRDGStats& Stats)
{
    Event.PayloadType = ESpanPayloadType::RDG;
    Event.Payload.RDG = Stats;
}

void FScopedThreadTimelineSpan::Finish()
{
    if (bFinished)
    {
        return;
    }
    bFinished = true;
    if (!FThreadTimelineProfiler::Get().IsEnabled())
    {
        return;
    }
    Event.EndUs = FThreadTimelineProfiler::Get().NowUs();
    FThreadTimelineProfiler::Get().RecordSpan(Event);
}
