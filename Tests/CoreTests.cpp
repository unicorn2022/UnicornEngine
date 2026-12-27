#include "CoreMinimal.h"
#include "Logging/LogMacros.h"
#include "Math/UnicornMath.h"
#include "HAL/TaskGraph.h"
#include "Localization/LocalizationManager.h"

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

    UNICORN_LOG(LogCore, Display, "CoreTests 全部通过！");
    return 0;
}
