#include "CoreMinimal.h"
#include "Logging/LogMacros.h"
#include "Math/UnicornMath.h"
#include "HAL/TaskGraph.h"
#include "Localization/LocalizationManager.h"
#include "Profiling/ThreadTimelineProfiler.h"

#include <cmath>

static bool ApproxEq(float A, float B, float Eps = 1e-4f)
{
    return std::fabs(A - B) <= Eps;
}

int main()
{
    SetCurrentThreadName("MainTestThread");
    UNICORN_LOG(LogCore, Display, "开始运行 CoreTests 单元测试...");

    // 1. Test FNamePool
    {
        const FName A("GPUDrivenVisibilityPass");
        const FName B("GPUDrivenVisibilityPass");
        const FName C("ForwardVisibilityPass");
        check(A == B);
        check(A != C);
        check(A.ToString() == "GPUDrivenVisibilityPass");
        UNICORN_LOG(LogCore, Display, "[PASS] FNamePool 哈希与还原测试");
    }

    // 2. Test UE Left-Handed Z-Up Math + Reversed-Z Perspective
    {
        const FVector Eye(0.0f, 0.0f, 0.0f);
        const FVector Target(100.0f, 0.0f, 0.0f); // +X Forward (100 cm)
        const FVector Up = FVector::UpVector();   // +Z Up
        const FMatrix View = FMatrix::LookAtLH(Eye, Target, Up);
        const FMatrix Proj = FMatrix::PerspectiveReversedZ(DegreesToRadians(60.0f), 16.0f / 9.0f, 10.0f);
        const FMatrix VP = Proj * View;

        // Point directly in front at 100 cm
        const FVector4 ClipCenter = VP.TransformFVector4(FVector4(100.0f, 0.0f, 0.0f, 1.0f));
        const float NdcX = ClipCenter.X / ClipCenter.W;
        const float NdcY = ClipCenter.Y / ClipCenter.W;
        const float NdcZ = ClipCenter.Z / ClipCenter.W;
        checkf(ApproxEq(NdcX, 0.0f), "Expected NdcX=0, got %f", NdcX);
        checkf(ApproxEq(NdcY, 0.0f), "Expected NdcY=0, got %f", NdcY);
        checkf(NdcZ > 0.0f && NdcZ < 1.0f, "Expected NdcZ in (0,1), got %f", NdcZ);

        // Near plane at 10 cm must map to Reversed-Z = 1.0
        const FVector4 ClipNear = VP.TransformFVector4(FVector4(10.0f, 0.0f, 0.0f, 1.0f));
        checkf(ApproxEq(ClipNear.Z / ClipNear.W, 1.0f), "Expected near Z=1.0, got %f", ClipNear.Z / ClipNear.W);

        // +Y Right must project to positive NDC X
        const FVector4 ClipRight = VP.TransformFVector4(FVector4(100.0f, 50.0f, 0.0f, 1.0f));
        check(ClipRight.X / ClipRight.W > 0.0f);

        // +Z Up must project to negative NDC Y (Vulkan Y-down clip space)
        const FVector4 ClipUp = VP.TransformFVector4(FVector4(100.0f, 0.0f, 50.0f, 1.0f));
        check(ClipUp.Y / ClipUp.W < 0.0f);

        UNICORN_LOG(LogCore, Display, "[PASS] 左手 Z-Up (1cm) LookAtLH + Reversed-Z 投影测试");
    }

    // 3. Test FTaskGraph parallel dispatch (1000 tasks)
    {
        FTaskGraph::Get().Initialize(4);
        std::atomic<int64> Sum{ 0 };
        TArray<FGraphEventRef> Events;
        Events.reserve(1000);
        for (int64 i = 1; i <= 1000; ++i)
        {
            Events.push_back(FTaskGraph::Get().DispatchTask([&Sum, i]() {
                Sum.fetch_add(i, std::memory_order_relaxed);
            }));
        }
        FTaskGraph::Get().WaitForEvents(Events);
        checkf(Sum.load() == 500500, "Expected 500500, got %lld", static_cast<long long>(Sum.load()));
        FTaskGraph::Get().Shutdown();
        UNICORN_LOG(LogCore, Display, "[PASS] FTaskGraph 1000 并发任务累加测试");
    }

    // 4. Test FLocalizationManager zh-CN / en-US hot switching
    {
        auto& Loc = FLocalizationManager::Get();
        check(Loc.LoadDefaultEngineLanguages());

        const FText Title = LOCTEXT("Panel_RenderGraph", "特效图编辑器");
        check(Loc.SetCulture("zh-CN"));
        checkf(Title.ToString() == "特效图编辑器", "Unexpected zh-CN: %s", Title.c_str());

        check(Loc.SetCulture("en-US"));
        checkf(Title.ToString() == "Render Graph Editor", "Unexpected en-US: %s", Title.c_str());

        const FText Fallback = LOCTEXT("NonExistent_Key", "默认回退文本");
        check(Fallback.ToString() == "默认回退文本");

        check(Loc.SetCulture("zh-CN"));
        UNICORN_LOG(LogCore, Display, "[PASS] FLocalizationManager 中英文热切换与回退测试");
    }

    // 5. Test Halton(2,3) jitter bounds and projection NDC offset
    {
        auto Halton = [](uint32 Index, uint32 Base) -> float
        {
            float F = 1.0f, R = 0.0f;
            while (Index > 0u)
            {
                F /= static_cast<float>(Base);
                R += F * static_cast<float>(Index % Base);
                Index /= Base;
            }
            return R;
        };

        const float W = 1280.0f, H = 720.0f;
        const FMatrix View = FMatrix::LookAtLH(FVector(0, 0, 0), FVector(100, 0, 0), FVector::UpVector());
        const FMatrix BaseProj = FMatrix::PerspectiveReversedZ(DegreesToRadians(52.0f), W / H, 10.0f);
        for (uint32 i = 1; i <= 16; ++i)
        {
            const float Jx = (2.0f * (Halton(i, 2u) - 0.5f)) / W;
            const float Jy = (2.0f * (Halton(i, 3u) - 0.5f)) / H;
            check(std::fabs(Jx) <= (1.0f / W) + 1e-6f);
            check(std::fabs(Jy) <= (1.0f / H) + 1e-6f);

            FMatrix JProj = BaseProj;
            JProj.M[2][0] += Jx;
            JProj.M[2][1] += Jy;
            const FVector4 Clip = (JProj * View).TransformFVector4(FVector4(100.0f, 0.0f, 0.0f, 1.0f));
            checkf(ApproxEq(Clip.X / Clip.W, Jx, 1e-5f), "Expected jitter NdcX=%f, got %f", Jx, Clip.X / Clip.W);
            checkf(ApproxEq(Clip.Y / Clip.W, Jy, 1e-5f), "Expected jitter NdcY=%f, got %f", Jy, Clip.Y / Clip.W);
        }
        UNICORN_LOG(LogCore, Display, "[PASS] Halton(2,3) 相机抖动范围与投影 NDC 偏移测试");
    }

    // 6. Test FThreadTimelineProfiler 3-frame capture, payloads, and time-hiding metrics
    {
        auto& Prof = FThreadTimelineProfiler::Get();
        Prof.Reset();

        auto PushSpan = [&](uint64 FrameIdx, EThreadLane Lane, ESpanCategory Cat, uint8 Depth,
                            uint64 StartUs, uint64 EndUs, const char* Name,
                            ESpanPayloadType PType = ESpanPayloadType::None)
        {
            FThreadSpanEvent Ev{};
            Ev.FrameIndex = FrameIdx;
            Ev.Lane = Lane;
            Ev.Category = Cat;
            Ev.PayloadType = PType;
            Ev.Depth = Depth;
            Ev.StartUs = StartUs;
            Ev.EndUs = EndUs;
            std::snprintf(Ev.Name, sizeof(Ev.Name), "%s", Name);
            if (PType == ESpanPayloadType::Transfer)
            {
                Ev.Payload.Transfer = { 14u, 23u * 1024u * 1024u, 6u, 8u, 12u };
            }
            else if (PType == ESpanPayloadType::Draw)
            {
                Ev.Payload.Draw = { 42u, 8u, 214800ull, 15u };
            }
            else if (PType == ESpanPayloadType::RDG)
            {
                Ev.Payload.RDG = { 28u, 4u, 19u, 128u * 1024u * 1024u };
            }
            Prof.RecordSpan(Ev);
        };

        // Simulate 6 frames spaced by 8.3ms (8300us); GT=4.2ms, RT=5.8ms, RHI=3.1ms, GPU=8.1ms
        for (uint64 f = 10; f <= 15; ++f)
        {
            const uint64 BaseUs = (f - 10) * 8300ull + 1000ull;
            PushSpan(f, EThreadLane::GameThread,   ESpanCategory::InputLogic,          0, BaseUs, BaseUs + 4200, "GT Frame");
            PushSpan(f, EThreadLane::GameThread,   ESpanCategory::InputLogic,          1, BaseUs, BaseUs + 2200, "输入与逻辑");
            PushSpan(f, EThreadLane::RenderThread, ESpanCategory::CommandRecordReplay, 0, BaseUs + 4300, BaseUs + 10100, "RT Frame");
            PushSpan(f, EThreadLane::RenderThread, ESpanCategory::RDGBuildCompile,     1, BaseUs + 4300, BaseUs + 5700, "RDG 编译", ESpanPayloadType::RDG);
            PushSpan(f, EThreadLane::RHIThread,    ESpanCategory::CommandRecordReplay, 0, BaseUs + 10200, BaseUs + 13300, "RHI Frame");
            PushSpan(f, EThreadLane::RHIThread,    ESpanCategory::ResourceTransfer,    1, BaseUs + 11000, BaseUs + 11800, "资源传输", ESpanPayloadType::Transfer);
            PushSpan(f, EThreadLane::GPUQueue,     ESpanCategory::DrawCompute,         0, BaseUs + 13400, BaseUs + 21500, "GPU Frame");
            PushSpan(f, EThreadLane::GPUQueue,     ESpanCategory::DrawCompute,         1, BaseUs + 14000, BaseUs + 17300, "几何绘制", ESpanPayloadType::Draw);
        }

        TArray<FFrameTimelineSnapshot> Recent;
        FPipelineSummaryMetrics Summary{};
        Prof.CaptureRecentFrames(3, Recent, Summary);

        check(Recent.size() == 3);
        check(Recent[0].FrameIndex == 13);
        check(Recent[1].FrameIndex == 14);
        check(Recent[2].FrameIndex == 15);

        check(ApproxEq(Summary.AvgGTMs, 4.2f, 0.05f));
        check(ApproxEq(Summary.AvgRTMs, 5.8f, 0.05f));
        check(ApproxEq(Summary.AvgRHIMs, 3.1f, 0.05f));
        check(ApproxEq(Summary.AvgGPUMs, 8.1f, 0.05f));
        check(ApproxEq(Summary.SerialSumMs, 21.2f, 0.05f));
        check(ApproxEq(Summary.ActualFrameMs, 8.3f, 0.05f));
        check(ApproxEq(Summary.HiddenMs, 12.9f, 0.05f));
        check(ApproxEq(Summary.HiddenRatioPct, 60.85f, 0.5f));
        check(ApproxEq(Summary.Speedup, 2.554f, 0.05f));
        check(Summary.BottleneckLane == EThreadLane::GPUQueue);

        bool FoundTransfer = false, FoundDraw = false, FoundRDG = false;
        for (const auto& S : Recent.back().Spans)
        {
            if (S.PayloadType == ESpanPayloadType::Transfer)
            {
                FoundTransfer = (S.Payload.Transfer.CopyCount == 14u && S.Payload.Transfer.TextureCount == 6u && S.Payload.Transfer.BarrierCount == 12u);
            }
            else if (S.PayloadType == ESpanPayloadType::Draw)
            {
                FoundDraw = (S.Payload.Draw.DrawCalls == 42u && S.Payload.Draw.Triangles == 214800ull);
            }
            else if (S.PayloadType == ESpanPayloadType::RDG)
            {
                FoundRDG = (S.Payload.RDG.ActivePasses == 28u && S.Payload.RDG.CulledPasses == 4u);
            }
        }
        check(FoundTransfer && FoundDraw && FoundRDG);
        Prof.Reset();
        UNICORN_LOG(LogCore, Display, "[PASS] FThreadTimelineProfiler 三帧采样、Payload 与时间掩盖指标测试");
    }

    UNICORN_LOG(LogCore, Display, "CoreTests 全部通过！");
    return 0;
}
