#pragma once

#include "CoreMinimal.h"

#include <atomic>
#include <chrono>
#include <mutex>

enum class EThreadLane : uint8
{
    GameThread   = 0,
    RenderThread = 1,
    RHIThread    = 2,
    GPUQueue     = 3,
    Count        = 4
};

enum class ESpanCategory : uint8
{
    InputLogic          = 0, // #14B8A6 青绿
    SceneSync           = 1, // #06B6D4 青
    EditorUI            = 2, // #EC4899 粉
    VisibilityCull      = 3, // #84CC16 黄绿
    RDGBuildCompile     = 4, // #8B5CF6 紫
    CommandRecordReplay = 5, // #3B82F6 蓝
    ResourceTransfer    = 6, // #F97316 橙
    DrawCompute         = 7, // #22C55E 绿
    LightingGI          = 8, // #F59E0B 琥珀
    PostProcess         = 9, // #A855F7 浅紫
    SubmitPresent       = 10,// #EAB308 黄
    SyncWait            = 11,// #EF4444 红斜纹
    Count               = 12
};

enum class ESpanPayloadType : uint8
{
    None     = 0,
    Transfer = 1,
    Draw     = 2,
    RDG      = 3
};

struct FTransferStats
{
    uint32 CopyCount    = 0;
    uint64 Bytes        = 0;
    uint16 TextureCount = 0;
    uint16 BufferCount  = 0;
    uint16 BarrierCount = 0;
};

struct FDrawStats
{
    uint32 DrawCalls   = 0;
    uint32 Dispatches  = 0;
    uint64 Triangles   = 0;
    uint16 PsoSwitches = 0;
};

struct FRDGStats
{
    uint32 ActivePasses      = 0;
    uint32 CulledPasses      = 0;
    uint32 BarrierCount      = 0;
    uint64 AliasedSavedBytes = 0;
};

union FSpanPayload
{
    FTransferStats Transfer;
    FDrawStats     Draw;
    FRDGStats      RDG;

    FSpanPayload() : Transfer{} {}
};

struct FThreadSpanEvent
{
    uint64           FrameIndex  = 0;
    EThreadLane      Lane        = EThreadLane::GameThread;
    ESpanCategory    Category    = ESpanCategory::InputLogic;
    ESpanPayloadType PayloadType = ESpanPayloadType::None;
    uint8            Depth       = 1; // 0 = frame outer block, 1 = substage segment
    uint64           StartUs     = 0;
    uint64           EndUs       = 0;
    char             Name[48]{};
    FSpanPayload     Payload{};

    double GetDurationMs() const
    {
        return (EndUs > StartUs) ? static_cast<double>(EndUs - StartUs) * 0.001 : 0.0;
    }
};

struct FFrameTimelineSnapshot
{
    uint64 FrameIndex   = 0;
    uint64 FrameStartUs = 0;
    TArray<FThreadSpanEvent> Spans;
};

struct FPipelineSummaryMetrics
{
    float       AvgGTMs        = 0.0f;
    float       AvgRTMs        = 0.0f;
    float       AvgRHIMs       = 0.0f;
    float       AvgGPUMs       = 0.0f;
    float       SerialSumMs    = 0.0f;
    float       ActualFrameMs  = 0.0f;
    float       HiddenMs       = 0.0f;
    float       HiddenRatioPct = 0.0f;
    float       Speedup        = 1.0f;
    EThreadLane BottleneckLane = EThreadLane::GPUQueue;
};

class FThreadTimelineProfiler
{
public:
    static constexpr uint32 MaxFrames        = 256;
    static constexpr uint32 MaxSpansPerFrame = 64;

    static FThreadTimelineProfiler& Get();

    uint64 NowUs() const;
    uint64 QpcToUs(uint64 QpcTicks) const;
    void SetGpuLaneCalibrated(bool bCalibrated) { bGpuLaneCalibrated.store(bCalibrated, std::memory_order_relaxed); }
    bool IsGpuLaneCalibrated() const { return bGpuLaneCalibrated.load(std::memory_order_relaxed); }
    void SetEnabled(bool bInEnabled) { bEnabled.store(bInEnabled, std::memory_order_relaxed); }
    bool IsEnabled() const { return bEnabled.load(std::memory_order_relaxed); }
    void Reset();
    void BeginFrame(uint64 FrameIndex);
    void RecordSpan(const FThreadSpanEvent& Event);

    // Captures up to MaxCaptureFrames most recent frames (sorted ascending by FrameIndex)
    // and computes rolling time-hiding metrics across completed frames in the 256-frame buffer.
    void CaptureRecentFrames(
        uint32 MaxCaptureFrames,
        TArray<FFrameTimelineSnapshot>& OutFrames,
        FPipelineSummaryMetrics& OutSummary) const;

    static const char* GetLaneName(EThreadLane Lane);
    static const char* GetCategoryName(ESpanCategory Category);

private:
    FThreadTimelineProfiler();

    struct FFrameBucket
    {
        bool   bValid       = false;
        uint64 FrameIndex   = 0;
        uint64 FrameStartUs = 0;
        uint32 SpanCount    = 0;
        FThreadSpanEvent Spans[MaxSpansPerFrame]{};
    };

    FFrameBucket& FindOrCreateBucketLocked(uint64 FrameIndex);

    std::chrono::steady_clock::time_point EpochTime;
    int64 EpochQpc = 0;
    int64 QpcFreq = 1;
    uint64 EpochMonotonicRawNs = 0;
    std::atomic<bool> bGpuLaneCalibrated{ false };
    std::atomic<bool> bEnabled{ true };
    mutable std::mutex Mutex;
    FFrameBucket Buckets[MaxFrames]{};
    uint64 LatestFrameIndex = 0;
    bool   bHasFrames       = false;
};

class FScopedThreadTimelineSpan
{
public:
    FScopedThreadTimelineSpan(
        uint64 InFrameIndex,
        EThreadLane InLane,
        ESpanCategory InCategory,
        const char* InName,
        uint8 InDepth = 1);

    ~FScopedThreadTimelineSpan();

    FScopedThreadTimelineSpan(const FScopedThreadTimelineSpan&) = delete;
    FScopedThreadTimelineSpan& operator=(const FScopedThreadTimelineSpan&) = delete;

    void SetTransferStats(const FTransferStats& Stats);
    void SetDrawStats(const FDrawStats& Stats);
    void SetRDGStats(const FRDGStats& Stats);
    void Finish();

private:
    FThreadSpanEvent Event{};
    bool bFinished = false;
};

#define UNICORN_TIMELINE_CONCAT_IMPL(a, b) a##b
#define UNICORN_TIMELINE_CONCAT(a, b) UNICORN_TIMELINE_CONCAT_IMPL(a, b)

#define UNICORN_TIMELINE_SCOPE(FrameIdx, Lane, Category, Name) \
    FScopedThreadTimelineSpan UNICORN_TIMELINE_CONCAT(_TimelineScope_, __LINE__)( \
        (FrameIdx), (Lane), (Category), (Name), 1)

#define UNICORN_TIMELINE_FRAME_SCOPE(FrameIdx, Lane, Name) \
    FScopedThreadTimelineSpan UNICORN_TIMELINE_CONCAT(_TimelineFrameScope_, __LINE__)( \
        (FrameIdx), (Lane), ESpanCategory::CommandRecordReplay, (Name), 0)
