#include "CoreMinimal.h"
#include "Logging/LogMacros.h"
#include "Misc/Paths.h"
#include "World.h"
#include "SkeletonAsset.h"
#include <cmath>
#include <filesystem>

int main()
{
    SetCurrentThreadName("EngineTestThread");
    UNICORN_LOG(LogTemp, Display, "开始运行 EngineTests 单元测试...");

    // 1. Test FAnimStateMachine default creation, transitions, and smooth cross-fade blending
    {
        FSkeletonData MockSkel;
        MockSkel.Clips.resize(3);
        MockSkel.Clips[0].Name = "Survey";
        MockSkel.Clips[1].Name = "Walk";
        MockSkel.Clips[2].Name = "Run";

        FAnimStateMachine SM = FAnimStateMachine::CreateDefaultForSkeleton(MockSkel);
        check(SM.States.size() == 3);
        check(SM.Transitions.size() == 4);
        check(SM.CurrentState == 0);
        check(!SM.IsBlending());

        FSkeletalPoseEval Eval;
        SM.Tick(0.05f, Eval);
        check(Eval.bUseExplicitPose);
        check(Eval.ClipA == 0);
        check(Eval.BlendAlpha == 0.0f);

        // Speed 0 -> 120 triggers Survey(0) -> Walk(1) with 0.35s cross-fade
        SM.SetFloatParam("Speed", 120.0f);
        SM.Tick(0.10f, Eval);
        check(SM.CurrentState == 1);
        check(SM.PrevState == 0);
        check(SM.IsBlending());
        check(Eval.ClipA == 0 && Eval.ClipB == 1);
        const float Alpha1 = Eval.BlendAlpha;
        check(Alpha1 >= 0.0f && Alpha1 < 1.0f);

        SM.Tick(0.175f, Eval);
        check(SM.IsBlending());
        const float Alpha2 = Eval.BlendAlpha;
        check(Alpha2 > Alpha1 && Alpha2 < 1.0f);

        // Finish blend
        SM.Tick(0.25f, Eval);
        check(!SM.IsBlending());
        check(Eval.ClipA == 1 && Eval.BlendAlpha == 0.0f);

        // Speed 120 -> 300 triggers Walk(1) -> Run(2)
        SM.SetFloatParam("Speed", 300.0f);
        SM.Tick(0.05f, Eval);
        check(SM.CurrentState == 2 && SM.PrevState == 1 && SM.IsBlending());

        // Speed 300 -> 0 transitions Run -> Walk -> Survey across frames
        SM.SetFloatParam("Speed", 0.0f);
        SM.Tick(0.40f, Eval);
        check(SM.CurrentState == 1);
        SM.Tick(0.40f, Eval);
        check(SM.CurrentState == 0);
        UNICORN_LOG(LogTemp, Display, "[PASS] FAnimStateMachine 状态过渡与 SmoothStep Cross-Fade 测试");
    }

    // 2. Test FSkeletalAnimTrack section evaluation & overlap cross-fade
    {
        FSkeletalAnimTrack Tr;
        Tr.TargetNodeId = 9;
        Tr.CachedNodeName = "Fox";
        Tr.AddSection({ 0.0f, 3.5f, 0u, 1.0f, true, 0.0f });
        Tr.AddSection({ 3.0f, 6.8f, 1u, 1.0f, true, 0.0f });
        Tr.AddSection({ 6.3f, 10.0f, 2u, 1.0f, true, 0.0f });

        FSkeletalPoseEval Eval;
        check(Tr.Evaluate(1.0f, Eval));
        check(Eval.bUseExplicitPose && Eval.ClipA == 0 && Eval.BlendAlpha == 0.0f);
        check(std::abs(Eval.TimeA - 1.0f) < 1e-4f);

        // Overlap midpoint [3.0, 3.5] -> 3.25 should give alpha = 0.5
        check(Tr.Evaluate(3.25f, Eval));
        check(Eval.bUseExplicitPose && Eval.ClipA == 0 && Eval.ClipB == 1);
        check(std::abs(Eval.BlendAlpha - 0.5f) < 1e-3f);

        // Single active section after overlap
        check(Tr.Evaluate(4.5f, Eval));
        check(Eval.ClipA == 1 && Eval.BlendAlpha == 0.0f);
        check(std::abs(Eval.TimeA - 1.5f) < 1e-4f);

        // Second overlap [6.3, 6.8] -> 6.55 midpoint
        check(Tr.Evaluate(6.55f, Eval));
        check(Eval.ClipA == 1 && Eval.ClipB == 2);
        check(std::abs(Eval.BlendAlpha - 0.5f) < 1e-3f);

        // Out-of-range hold
        check(Tr.Evaluate(12.0f, Eval));
        check(Eval.ClipA == 2 && Eval.BlendAlpha == 0.0f);
        UNICORN_LOG(LogTemp, Display, "[PASS] FSkeletalAnimTrack 单片段与重叠 Cross-Fade 评估测试");
    }

    // 3. Test Fox.uscene CPU load with SkeletalTracks, SkelAnimMode, SkelStateMachine & roundtrip save
    {
        const FString FoxScene = FPaths::ScenesDir() + "/Fox/Fox.uscene";
        if (std::filesystem::exists(FoxScene))
        {
            UWorld World;
            check(World.PrepareSceneFromFileCPU(FoxScene, nullptr));
            check(World.AnimationSequence.SkeletalTracks.size() == 1);
            check(World.AnimationSequence.SkeletalTracks[0].Sections.size() == 3);

            FSceneNode* FoxNode = nullptr;
            for (const auto& N : World.Nodes)
            {
                if (N && N->Type == ESceneNodeType::SkeletalMesh) { FoxNode = N.get(); break; }
            }
            check(FoxNode != nullptr);
            check(FoxNode->SkelAnimMode == ESkeletalAnimMode::Sequencer);
            check(FoxNode->SkelStateMachine.States.size() == 3);
            check(FoxNode->SkelStateMachine.Transitions.size() == 4);

            const FString TmpScene = FPaths::CacheDir() + "/Tests/PIE_RoundtripTest.uscene";
            const FString CacheDir = FPaths::SceneAssetCacheDir(World.SceneDirectory);
            check(World.SaveSceneToFile(TmpScene, /*bUpdateActivePaths=*/false, CacheDir));

            UWorld Reloaded;
            check(Reloaded.PrepareSceneFromFileCPU(TmpScene, nullptr));
            check(Reloaded.AnimationSequence.SkeletalTracks.size() == 1);
            check(Reloaded.AnimationSequence.SkeletalTracks[0].Sections.size() == 3);
            std::filesystem::remove(TmpScene);
            UNICORN_LOG(LogTemp, Display, "[PASS] Fox.uscene 骨骼轨道/状态机/AssetCacheDir 往返序列化测试");
        }
    }

    UNICORN_LOG(LogTemp, Display, "EngineTests 全部通过！");
    return 0;
}
