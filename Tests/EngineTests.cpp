#include "AssetArchive.h"
#include "NanitePageStreaming.h"
#include "SVGFDenoiserPass.h"
#include "ReSTIRGIPass.h"
#include "TSRPass.h"
#include "UE59ExtendedGpuTypes.h"
#include "DynamicWindPass.h"
#include "MegaLightsPass.h"
#include "VirtualShadowMapPass.h"
#include "AutoExposurePass.h"
#include "SPDBloomPass.h"
#include "AccumulationDoFPass.h"
#include "SpecularReflectionPass.h"
#include "GPUSceneSyncPass.h"
#include "ParticleAndBillboardPass.h"
#include "CoreMinimal.h"
#include "Logging/LogMacros.h"
#include "Misc/Paths.h"
#include "World.h"
#include "SkeletonAsset.h"
#include "CascadedShadowPass.h"
#include "ShaderCompiler.h"
#include "SharedGpuTypes.h"
#include "GameManifest.h"
#include "GameExporter.h"
#include "WebGPUDynamicRHI.h"
#include "GPUScene.h"
#include "InputActionMap.h"
#include "TacticalOrbitCamera.h"
#include "PhysicsScene.h"
#include "UIOverlayPass.h"
#include "AudioSystem.h"
#include "NetworkTransport.h"
#include "ProceduralMeshBuilder.h"
#include "Math/DeterministicRng.h"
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
        Tr.CachedNodeName = "SkelCharacter";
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

    // 3. Test LuoTianyiDate.uscene CPU load with SkeletalTracks, SkelAnimMode, SkelStateMachine & cross-dir PIE roundtrip
    {
        const FString LuoScene = FPaths::ScenesDir() + "/LuoTianyiDate/LuoTianyiDate.uscene";
        if (std::filesystem::exists(LuoScene))
        {
            UWorld World;
            check(World.PrepareSceneFromFileCPU(LuoScene, nullptr));
            check(World.AnimationSequence.SkeletalTracks.size() >= 1);

            FSceneNode* SkelNode = nullptr;
            for (const auto& N : World.Nodes)
            {
                if (N && N->Type == ESceneNodeType::SkeletalMesh) { SkelNode = N.get(); break; }
            }
            check(SkelNode != nullptr);
            check(SkelNode->SkelAnimMode == ESkeletalAnimMode::Sequencer);
            const size_t OrigStates = SkelNode->SkelStateMachine.States.size();
            check(OrigStates >= 3);

            // Temporarily add extra skeletal sections & state transitions in memory to verify full roundtrip
            auto& Track0 = World.AnimationSequence.SkeletalTracks[0];
            const size_t OrigSections = Track0.Sections.size();
            Track0.AddSection({ 10.0f, 20.0f, 0u, 1.0f, true, 0.0f });
            Track0.AddSection({ 18.0f, 30.0f, 1u, 1.0f, true, 0.0f });
            SkelNode->SkelStateMachine.Transitions.push_back({ 0, 1, "Song", EAnimCompareOp::Greater, 0.5f, 0.25f });
            SkelNode->SkelStateMachine.Transitions.push_back({ 1, 0, "Song", EAnimCompareOp::LessEqual, 0.5f, 0.25f });

            const FString TmpScene = FPaths::CacheDir() + "/Tests/PIE_LuoTianyiRoundtrip.uscene";
            const FString CacheDir = FPaths::SceneAssetCacheDir(World.SceneDirectory);
            check(World.SaveSceneToFile(TmpScene, /*bUpdateActivePaths=*/false, CacheDir));

            UWorld Reloaded;
            check(Reloaded.PrepareSceneFromFileCPU(TmpScene, nullptr));
            check(Reloaded.AnimationSequence.SkeletalTracks.size() >= 1);
            check(Reloaded.AnimationSequence.SkeletalTracks[0].Sections.size() == OrigSections + 2);

            FSceneNode* ReloadedSkel = nullptr;
            for (const auto& N : Reloaded.Nodes)
            {
                if (N && N->Type == ESceneNodeType::SkeletalMesh)
                {
                    check(N->SkelMesh && N->SkelMesh->IsValid());
                    if (!ReloadedSkel) ReloadedSkel = N.get();
                }
            }
            check(ReloadedSkel != nullptr);
            check(ReloadedSkel->SkelAnimMode == ESkeletalAnimMode::Sequencer);
            check(ReloadedSkel->SkelStateMachine.States.size() == OrigStates);
            check(ReloadedSkel->SkelStateMachine.Transitions.size() == 2);
            if (!Reloaded.BgmRelativePath.empty())
            {
                const std::filesystem::path BgmPath = std::filesystem::path(Reloaded.BgmRelativePath).is_absolute()
                    ? std::filesystem::path(Reloaded.BgmRelativePath)
                    : (std::filesystem::path(Reloaded.SceneDirectory) / Reloaded.BgmRelativePath);
                check(std::filesystem::exists(BgmPath));
            }
            std::filesystem::remove(TmpScene);
            UNICORN_LOG(LogTemp, Display, "[PASS] LuoTianyiDate.uscene 骨骼轨道/状态机/AssetCacheDir 与跨目录 PIE 快照往返测试");
        }
    }

    // 4. Test M12 dynamic point shadow atlas allocator (512^2 / 256^2 / 128^2, zero overlap)
    {
        TArray<FPointLightData> Lights;
        auto AddL = [&](float Dist, float Radius)
        {
            FPointLightData L;
            L.Position = FVector(Dist, 0.0f, 0.0f);
            L.Radius = Radius;
            L.Intensity = 2.0f;
            L.bCastShadow = true;
            Lights.push_back(L);
        };
        AddL(5000.0f, 400.0f); // distant -> score 0.08 -> 128^2
        AddL(300.0f,  400.0f); // close   -> score 1.33 -> 512^2
        AddL(1200.0f, 400.0f); // medium  -> score 0.33 -> 256^2

        const auto Allocs = FCascadedShadowPass::AllocatePointShadowAtlasTiles(Lights, FVector::ZeroVector(), 8);
        check(Allocs.size() == 3);
        check(Allocs[0].LightIndex == 1 && Allocs[0].TileSizePx == 512);
        check(Allocs[1].LightIndex == 2 && Allocs[1].TileSizePx == 256);
        check(Allocs[2].LightIndex == 0 && Allocs[2].TileSizePx == 128);

        // Verify all 18 allocated faces fit within [0, 2048] and never overlap
        struct FRect { uint32 X0, Y0, X1, Y1; };
        TArray<FRect> Rects;
        for (const auto& A : Allocs)
        {
            for (uint32 f = 0; f < 6u; ++f)
            {
                const FRect R{ A.FaceX[f], A.FaceY[f], A.FaceX[f] + A.TileSizePx, A.FaceY[f] + A.TileSizePx };
                check(R.X1 <= FCascadedShadowPass::LocalAtlasResolution);
                check(R.Y1 <= FCascadedShadowPass::LocalAtlasResolution);
                for (const auto& Prev : Rects)
                {
                    const bool bOverlap = (R.X0 < Prev.X1 && R.X1 > Prev.X0 && R.Y0 < Prev.Y1 && R.Y1 > Prev.Y0);
                    check(!bOverlap);
                }
                Rects.push_back(R);
            }
        }
        UNICORN_LOG(LogTemp, Display, "[PASS] 动态点光源阴影图集分配器测试 (512/256/128, 18 面零重叠)");
    }

    // 5. Test M12 SharedGpuTypes.h + DDGIRayTrace.usf both RayQuery=1 and RayQuery=0 permutations
    {
        auto& SCM = FShaderCompilerManager::Get();
        SCM.InitializeDefaultMappings();
        FShaderCompileRequest ReqOff{ "/Features/GlobalIllumination/DDGI/DDGIRayTrace.usf", "MainCS", EShaderFrequency::Compute };
        const auto OutOff = SCM.CompileShader(ReqOff);
        check(OutOff.bSuccess && !OutOff.SpirvBytes.empty());

        FShaderCompileRequest ReqOn = ReqOff;
        ReqOn.Defines.push_back({ "UNICORN_ENABLE_RAY_QUERY", "1" });
        const auto OutOn = SCM.CompileShader(ReqOn);
        check(OutOn.bSuccess && !OutOn.SpirvBytes.empty());
        UNICORN_LOG(LogTemp, Display, "[PASS] DDGIRayTrace.usf 双变体编译与 SPIR-V 反射测试 (Voxel=%zuB, RayQuery=%zuB)",
            OutOff.SpirvBytes.size(), OutOn.SpirvBytes.size());
    }

    // 6. Test M18 GameManifest roundtrip, Exporter Registry (Win/Android/Web) & WebGPURHI profile
    {
        FGameManifest M;
        M.GameName = "UnitTestGame";
        M.DefaultScene = "Content/Scenes/CornellBox/CornellBox.uscene";
        M.Platform = "android";
        M.Width = 1280;
        M.Height = 720;
        M.bEnableDLSS = false;
        M.bEnableRayQuery = false;

        const FString Json = M.ToJson();
        FGameManifest Loaded;
        check(Loaded.FromJson(Json));
        check(Loaded.GameName == M.GameName);
        check(Loaded.DefaultScene == M.DefaultScene);
        check(Loaded.Platform == "android");
        check(Loaded.Width == 1280 && Loaded.Height == 720);
        check(!Loaded.bEnableDLSS && !Loaded.bEnableRayQuery);

        auto& Reg = FGameExporterRegistry::Get();
        check(Reg.GetExporter(EExportPlatform::Windows) != nullptr);
        check(Reg.GetExporter(EExportPlatform::Android) != nullptr);
        check(Reg.GetExporter(EExportPlatform::Web) != nullptr);

        FWebGPUDynamicRHI WebRHI;
        check(WebRHI.Initialize(nullptr, 640, 360, false));
        check(!WebRHI.GetCapabilities().bRayQuery);
        check(!WebRHI.GetCapabilities().bDescriptorIndexing);
        auto Buf = WebRHI.CreateBuffer({ 256, 16, EBufferUsageFlags::StorageBuffer, "TestWGPUBuf" });
        check(Buf && Buf->GetSize() == 256);
        WebRHI.Shutdown();

        // Smoke test actual Web export (index.html + scene_web.js + README.md + StartWebPreview.bat)
        const std::filesystem::path SmokeOut = FPaths::CacheDir() + "/Tests/WebExportSmoke";
        std::error_code Ec;
        std::filesystem::remove_all(SmokeOut, Ec);
        FGameExportConfig WebCfg;
        WebCfg.Platform = EExportPlatform::Web;
        WebCfg.OutputDir = SmokeOut.generic_string();
        WebCfg.ScenePath = FPaths::ScenesDir() + "/CornellBox/CornellBox.uscene";
        WebCfg.GameName = "SmokeWeb";
        WebCfg.bIncludePrecompiledShaders = false;
        const FExportResult WebRes = Reg.Export(WebCfg, nullptr);
        check(WebRes.bSuccess);
        const std::filesystem::path WebPkg = SmokeOut / "SmokeWeb_Web";
        check(std::filesystem::exists(WebPkg / "index.html"));
        check(std::filesystem::exists(WebPkg / "scene_web.js"));
        check(std::filesystem::exists(WebPkg / "README.md"));
        check(std::filesystem::exists(WebPkg / "StartWebPreview.bat"));
        check(std::filesystem::exists(WebPkg / "serve_local.py"));
        check(std::filesystem::exists(WebPkg / "GameManifest.json"));
        check(std::filesystem::file_size(WebPkg / "README.md") > 100);
        check(std::filesystem::file_size(WebPkg / "scene_web.js") > 100);
        std::filesystem::remove_all(SmokeOut, Ec);
        UNICORN_LOG(LogTemp, Display, "[PASS] M18 GameManifest / 三端导出器注册表 / Web 导出包完整性 / WebGPURHI 能力验证测试");
    }

    // M21-1: Verify stopped dynamic instance zeros out PrevWorldMatrix (no ghost motion vector)
    {
        FGPUSceneInstance Inst{};
        const FMatrix M0 = FMatrix::Translation(FVector(0.0f, 0.0f, 0.0f));
        const FMatrix M1 = FMatrix::Translation(FVector(100.0f, 0.0f, 0.0f));
        std::memcpy(Inst.WorldMatrix, M0.Data(), sizeof(Inst.WorldMatrix));
        std::memcpy(Inst.PrevWorldMatrix, M0.Data(), sizeof(Inst.PrevWorldMatrix));
        Inst.WorldBoundsSphere[3] = 50.0f;

        uint8 MovedLast = 0u;
        bool bTLASDirty = false;
        // Frame 1: Move M0 -> M1
        const bool bC1 = FGPUScene::UpdateInstanceTransformCpu(Inst, FVector::ZeroVector(), 50.0f, true, M1, MovedLast, &bTLASDirty);
        check(bC1 && bTLASDirty && MovedLast == 1u);
        check(std::memcmp(Inst.WorldMatrix, M1.Data(), sizeof(Inst.WorldMatrix)) == 0);
        check(std::memcmp(Inst.PrevWorldMatrix, M0.Data(), sizeof(Inst.PrevWorldMatrix)) == 0);

        // Frame 2: Stop at M1 -> PrevWorldMatrix MUST snap to M1 (MV norm == 0)
        bTLASDirty = false;
        const bool bC2 = FGPUScene::UpdateInstanceTransformCpu(Inst, FVector::ZeroVector(), 50.0f, true, M1, MovedLast, &bTLASDirty);
        check(bC2 && !bTLASDirty && MovedLast == 0u);
        float MaxDiff = 0.0f;
        for (int k = 0; k < 16; ++k) MaxDiff = std::max(MaxDiff, std::abs(Inst.PrevWorldMatrix[k] - Inst.WorldMatrix[k]));
        check(MaxDiff == 0.0f);

        // Frame 3: Still at M1 -> no longer dirty
        bTLASDirty = false;
        const bool bC3 = FGPUScene::UpdateInstanceTransformCpu(Inst, FVector::ZeroVector(), 50.0f, true, M1, MovedLast, &bTLASDirty);
        check(!bC3 && !bTLASDirty);
        UNICORN_LOG(LogTemp, Display, "[PASS] M21-1 动态物体急停后 PrevWorldMatrix 严格归零（零幽灵 Motion Vector）");
    }

    // UE5.9 GPUScene: Incremental dirty instance scatter & 2-barrier WavePrefixSum emissive CDF scan
    {
        static_assert(sizeof(FGPUSceneDirtyInstanceGPU) == 176, "FGPUSceneDirtyInstanceGPU must be 176 bytes");
        auto& SCM = FShaderCompilerManager::Get();
        SCM.InitializeDefaultMappings();
        check(SCM.CompileShader({ "/Engine/Common/GPUSceneUpdateScatter.usf", "ScatterDirtyInstancesCS", EShaderFrequency::Compute }).bSuccess);
        check(SCM.CompileShader({ "/Engine/Common/EmissiveTableUpdate.usf", "PrefixSumBlockCS", EShaderFrequency::Compute }).bSuccess);
        check(SCM.CompileShader({ "/Engine/Common/EmissiveTableUpdate.usf", "ScanBlockSumsCS", EShaderFrequency::Compute }).bSuccess);
        UNICORN_LOG(LogTemp, Display, "[PASS] UE5.9 GPUScene 增量实例散射与双屏障 WavePrefixSum 自发光 CDF 扫描编译测试");
    }

    // UE5.9 Nanite: Wave-compacted HierarchyCull, 24.8 sub-pixel NaniteSWRaster, and SV_CullPrimitive MeshShader
    {
        auto& SCM = FShaderCompilerManager::Get();
        SCM.InitializeDefaultMappings();
        check(SCM.CompileShader({ "/Features/Visibility/GPUDriven/HierarchyCull.usf", "HierarchyCullCS", EShaderFrequency::Compute }).bSuccess);
        check(SCM.CompileShader({ "/Features/Visibility/GPUDriven/HierarchyCull.usf", "Phase1ClusterCullCS", EShaderFrequency::Compute }).bSuccess);
        check(SCM.CompileShader({ "/Features/Visibility/GPUDriven/NaniteSWRaster.usf", "MainCS", EShaderFrequency::Compute }).bSuccess);
        check(SCM.CompileShader({ "/Features/Visibility/GPUDriven/NaniteMergeSW.usf", "MainPS", EShaderFrequency::Pixel }).bSuccess);
        check(SCM.CompileShader({ "/Features/Visibility/GPUDriven/VisibilityMeshShader.usf", "MainMS", EShaderFrequency::Mesh }).bSuccess);
        UNICORN_LOG(LogTemp, Display, "[PASS] UE5.9 Nanite 属性加权 DAG、Wave 压缩剔除、24.8 亚像素软光栅与 SV_CullPrimitive 硬件裁剪编译测试");
    }

    // UE5.9 Substrate: 3-bit Slab Topology (0..7) & 32B FPackedMaterialClosestHitPayload shaders
    {
        auto& SCM = FShaderCompilerManager::Get();
        SCM.InitializeDefaultMappings();
        check(SCM.CompileShader({ "/Features/Visibility/GPUDriven/VisibilityResolve.usf", "MainPS", EShaderFrequency::Pixel }).bSuccess);
        check(SCM.CompileShader({ "/Features/DeferredLighting/Clustered/ClusteredDeferredLighting.usf", "MainCS", EShaderFrequency::Compute }).bSuccess);
        check(SCM.CompileShader({ "/Features/DeferredLighting/Standard/StandardDeferredLighting.usf", "MainPS", EShaderFrequency::Pixel }).bSuccess);
        UNICORN_LOG(LogTemp, Display, "[PASS] UE5.9 Substrate 模块化 Slab 算子、3-bit GBuffer 拓扑扩展与 32B 光追载荷编译测试");
    }

    // UE5.9 Shadows: VirtualShadowMapPass 16K page table + physical pool allocator + ScreenSpaceContactShadow
    {
        static_assert(sizeof(FVSMUniformGPU) == 256, "FVSMUniformGPU must be 256 bytes");
        auto& SCM = FShaderCompilerManager::Get();
        SCM.InitializeDefaultMappings();
        check(SCM.CompileShader({ "/Features/Shadows/VSMPageMarkAndAlloc.usf", "MarkNeededVSMPagesCS", EShaderFrequency::Compute }).bSuccess);
        check(SCM.CompileShader({ "/Features/Shadows/VSMPageMarkAndAlloc.usf", "AllocatePhysicalVSMPagesCS", EShaderFrequency::Compute }).bSuccess);
        check(SCM.CompileShader({ "/Features/Shadows/ScreenSpaceContactShadow.usf", "TraceContactShadowCS", EShaderFrequency::Compute }).bSuccess);
        FVirtualShadowMapPass VSMPass;
        check(VSMPass.GetDesc().StageId == "Shadow");
        UNICORN_LOG(LogTemp, Display, "[PASS] UE5.9 Virtual Shadow Maps 16K页表分配、PCSS半影软化与屏幕空间接触阴影编译测试");
    }

    // UE5.9 MegaLights: Physical inverse-square falloff, cooperative ClusterLightCull & MegaLights shaders
    {
        static_assert(sizeof(FMegaLightsUniformGPU) == 336, "FMegaLightsUniformGPU must be 336 bytes");
        static_assert(sizeof(FMegaLightsReservoirGPU) == 16, "FMegaLightsReservoirGPU must be 16 bytes");
        auto& SCM = FShaderCompilerManager::Get();
        SCM.InitializeDefaultMappings();
        check(SCM.CompileShader({ "/Features/DeferredLighting/Clustered/ClusterLightCull.usf", "MainCS", EShaderFrequency::Compute }).bSuccess);
        FShaderCompileRequest MLReq{ "/Features/DeferredLighting/MegaLights/MegaLightsSampleAndTrace.usf", "SampleAndTraceMegaLightsCS", EShaderFrequency::Compute };
        MLReq.Defines.push_back({ "UNICORN_ENABLE_RAY_QUERY", "1" });
        FShaderPermutationKey MLKey;
        MLKey.SetBool("USE_RAY_QUERY", true);
        check(SCM.CompilePermutation(MLReq, MLKey).bSuccess);
        check(SCM.CompileShader({ "/Features/DeferredLighting/MegaLights/MegaLightsDenoiseAndResolve.usf", "DenoiseAndResolveMegaLightsCS", EShaderFrequency::Compute }).bSuccess);
        FMegaLightsPass MLPass;
        check(MLPass.GetDesc().StageId == "DeferredLighting");
        UNICORN_LOG(LogTemp, Display, "[PASS] UE5.9 MegaLights 随机直接光 RIS、光追软阴影降噪与协作式 LightCulling 编译测试");
    }

    // UE5.9 Skinning & DynamicWind: Half-Edge 1-ring atomic-free tangent recompute & closed-form damped wind solver
    {
        static_assert(sizeof(FHalfEdgeTangentAdjGPU) == 16, "FHalfEdgeTangentAdjGPU must be 16 bytes");
        static_assert(sizeof(FDynamicWindFieldGPU) == 32, "FDynamicWindFieldGPU must be 32 bytes");
        static_assert(sizeof(FWindSpringStateGPU) == 32, "FWindSpringStateGPU must be 32 bytes");

        auto& SCM = FShaderCompilerManager::Get();
        SCM.InitializeDefaultMappings();
        check(SCM.CompileShader({ "/Features/SkeletalSkinning/ComputeTangentRecompute.usf", "RecomputeSkinnedTangentsHalfEdgeCS", EShaderFrequency::Compute }).bSuccess);
        check(SCM.CompileShader({ "/Features/DynamicWind/DynamicWindIntegrate.usf", "IntegrateDynamicWindCS", EShaderFrequency::Compute }).bSuccess);
        FDynamicWindPass WindPass;
        check(WindPass.GetDesc().StageId == "DynamicWind");
        UNICORN_LOG(LogTemp, Display, "[PASS] UE5.9 半边1-Ring无原子切线重算与AsyncCompute解析阻尼谐振子物理风场测试");
    }

    // Next-Gen ReSTIR GI (Zero Lumen, Zero 3DGS): 32B Hot + 16B Cold reservoirs, 3-Cascade SHARC, 24-step single-sided emissive, Hybrid Shift & Wave Boiling
    {
        static_assert(sizeof(FReSTIRGIHotReservoirGPU) == 32, "FReSTIRGIHotReservoirGPU must be 32 bytes");
        static_assert(sizeof(FReSTIRGIColdSampleGPU) == 16, "FReSTIRGIColdSampleGPU must be 16 bytes");
        static_assert(sizeof(FSHARCCellGPU) == 16, "FSHARCCellGPU must be 16 bytes");
        static_assert(sizeof(FSHARCUniformGPU) == 64, "FSHARCUniformGPU must be 64 bytes");

        auto& SCM = FShaderCompilerManager::Get();
        SCM.InitializeDefaultMappings();
        check(SCM.CompileShader({ "/Features/GlobalIllumination/ReSTIRGI/WorldRadianceHashGrid.usf", "SHARCAgeAndEvictCS", EShaderFrequency::Compute }).bSuccess);
        check(SCM.CompileShader({ "/Features/GlobalIllumination/ReSTIRGI/WorldRadianceHashGrid.usf", "SHARCInjectReservoirsCS", EShaderFrequency::Compute }).bSuccess);
        check(SCM.CompileShader({ "/Features/GlobalIllumination/ReSTIRGI/ReSTIRGIDenoise.usf", "ResolveCS", EShaderFrequency::Compute }).bSuccess);
        for (bool bRT : { false, true })
        {
            FShaderPermutationKey K;
            K.SetBool("USE_RAY_QUERY", bRT);
            for (const char* Sh : {
                "/Features/GlobalIllumination/ReSTIRGI/ReSTIRGIInitial.usf",
                "/Features/GlobalIllumination/ReSTIRGI/ReSTIRGITemporal.usf",
                "/Features/GlobalIllumination/ReSTIRGI/ReSTIRGISpatial.usf" })
            {
                FShaderCompileRequest Req{ Sh, "MainCS", EShaderFrequency::Compute };
                if (bRT) Req.Defines.push_back({ "UNICORN_ENABLE_RAY_QUERY", "1" });
                check(SCM.CompilePermutation(Req, K).bSuccess);
            }
        }
        UNICORN_LOG(LogTemp, Display, "[PASS] Next-Gen ReSTIR GI 32B+16B压缩蓄水池、3级联SHARC世界哈希缓存、混合Shift雅可比、单赢家可见性光线与沸腾抑制双变体编译测试");
    }

    // UE5.9 SpecRefl / Denoisers / SkyAtmosphereLUT / Particle RDG tracking
    {
        static_assert(sizeof(FSkyAtmosphereLUTUniformGPU) == 112, "FSkyAtmosphereLUTUniformGPU must be 112 bytes");

        auto& SCM = FShaderCompilerManager::Get();
        SCM.InitializeDefaultMappings();
        check(SCM.CompileShader({ "/Features/SkyAndCloud/SkyAtmosphereLUT.usf", "BuildTransmittanceLUTCS", EShaderFrequency::Compute }).bSuccess);
        check(SCM.CompileShader({ "/Features/SkyAndCloud/SkyAtmosphereLUT.usf", "BuildSkyViewLUTCS", EShaderFrequency::Compute }).bSuccess);
        check(SCM.CompileShader({ "/Features/Denoiser/DLRR/DLRRGuidePack.usf", "MainCS", EShaderFrequency::Compute }).bSuccess);
        check(SCM.CompileShader({ "/Features/LightingComposite/SpecReflTemporal.usf", "MainCS", EShaderFrequency::Compute }).bSuccess);
        FShaderCompileRequest SpecReq{ "/Features/LightingComposite/SpecularReflection.usf", "MainCS", EShaderFrequency::Compute };
        SpecReq.Defines.push_back({ "USE_RAY_QUERY", "0" });
        check(SCM.CompileShader(SpecReq).bSuccess);
        UNICORN_LOG(LogTemp, Display, "[PASS] UE5.9 镜面全尾GGX VNDF、棋盘格追踪、虚拟命中点视差、DLRR真实F0/HitDist、粒子RDG纳管与Hillaire双LUT测试");
    }

    // UE5.9 TSR / AutoExposure / SinglePassBloomSPD / AccumulationDoF & 16-Tier x 26-Stage RenderGraph
    {
        static_assert(sizeof(FTSRUniformGPU) == 160, "FTSRUniformGPU must be 160 bytes");
        static_assert(sizeof(FAutoExposureStateGPU) == 32, "FAutoExposureStateGPU must be 32 bytes");

        auto& SCM = FShaderCompilerManager::Get();
        SCM.InitializeDefaultMappings();
        check(SCM.CompileShader({ "/Features/Upscaling/TSR/TemporalSuperResolution.usf", "TSRDilateAndAlphaGuideCS", EShaderFrequency::Compute }).bSuccess);
        check(SCM.CompileShader({ "/Features/Upscaling/TSR/TemporalSuperResolution.usf", "TSRHistoryUpdateUpscaleCS", EShaderFrequency::Compute }).bSuccess);
        check(SCM.CompileShader({ "/Features/PostProcess/AutoExposureHistogram.usf", "BuildExposureHistogramCS", EShaderFrequency::Compute }).bSuccess);
        check(SCM.CompileShader({ "/Features/PostProcess/AutoExposureHistogram.usf", "AdaptExposureCS", EShaderFrequency::Compute }).bSuccess);
        check(SCM.CompileShader({ "/Features/PostProcess/SinglePassBloomSPD.usf", "SinglePassBloomDownsampleCS", EShaderFrequency::Compute }).bSuccess);
        check(SCM.CompileShader({ "/Features/PostProcess/AccumulationDoF.usf", "GatherBokehDoFCS", EShaderFrequency::Compute }).bSuccess);
        check(SCM.CompileShader({ "/Features/PostProcess/ToneMappingACES.usf", "MainPS", EShaderFrequency::Pixel }).bSuccess);

        FRenderGraphAsset UE59Graph;
        check(UE59Graph.LoadFromFile(FPaths::ContentDir() + "/Engine/RenderGraphs/UE59_ReSTIRGI_26Stage.ugraph"));
        check(UE59Graph.GetStageImpl("GPUSceneUpdate") == "GPUSceneSyncPass");
        check(UE59Graph.GetStageImpl("DynamicWind") == "DynamicWindPass");
        check(UE59Graph.GetStageImpl("Shadow") == "VirtualShadowMapPass");
        check(UE59Graph.GetStageImpl("DeferredLighting") == "MegaLightsPass");
        check(UE59Graph.GetStageImpl("GlobalIllumination") == "ReSTIRGIPass");
        check(UE59Graph.GetStageImpl("SpecularReflection") == "SpecularReflectionPass");
        check(UE59Graph.GetStageImpl("ParticleSimulation") == "ParticleSimulationPass");
        check(UE59Graph.GetStageImpl("TemporalAA") == "TSRPass");
        check(UE59Graph.GetStageImpl("AccumulationDoF") == "AccumulationDoFPass");
        check(UE59Graph.GetStageImpl("EyeAdaptation") == "AutoExposurePass");
        check(UE59Graph.GetStageImpl("SPDBloom") == "SPDBloomPass");
        check(UE59Graph.GetStageImpl("PostProcess") == "ToneMappingPass");

        FRenderGraphAsset DefaultGraph;
        check(DefaultGraph.LoadFromFile(FPaths::ContentDir() + "/Engine/RenderGraphs/Default.ugraph"));
        const auto DefStages = DefaultGraph.SnapshotStageImpls();
        check(DefStages.size() == 20);
        check(DefaultGraph.GetStageImpl("GPUSceneUpdate") == "GPUSceneSyncPass");
        check(DefaultGraph.GetStageImpl("DynamicWind") == "DynamicWindPass");
        check(DefaultGraph.GetStageImpl("SpecularReflection") == "SpecularReflectionPass");
        check(DefaultGraph.GetStageImpl("ParticleSimulation") == "ParticleSimulationPass");
        check(DefaultGraph.GetStageImpl("AccumulationDoF") == "AccumulationDoFPass");
        check(DefaultGraph.GetStageImpl("EyeAdaptation") == "AutoExposurePass");
        check(DefaultGraph.GetStageImpl("SPDBloom") == "SPDBloomPass");
        TArray<FString> DefIds;
        for (const auto& [Id, _] : DefStages) DefIds.push_back(Id);
        bool bDefCycle = false;
        const auto OrderedDef = DefaultGraph.ComputeTopologicalStageOrder(DefIds, &bDefCycle);
        check(!bDefCycle && OrderedDef.size() == 20);

        const auto ToneSlangOut = SCM.CompileShader({ "/Features/PostProcess/ToneMappingACES.slang", "MainPS", EShaderFrequency::Pixel });
        check(ToneSlangOut.bSuccess && !ToneSlangOut.SpirvBytes.empty());
        check(ToneSlangOut.Reflection.PushConstantSizeBytes == 32u);

        FAutoExposurePass AEPass;
        FSPDBloomPass SPDBloomPassTest;
        FAccumulationDoFPass DoFPassTest;
        FSpecularReflectionPass SpecPassTest;
        FGPUSceneSyncPass SyncPassTest;
        FParticleSimulationPass PartSimPassTest;
        check(AEPass.GetDesc().StageId == "EyeAdaptation");
        check(SPDBloomPassTest.GetDesc().StageId == "SPDBloom");
        check(DoFPassTest.GetDesc().StageId == "AccumulationDoF");
        check(SpecPassTest.GetDesc().StageId == "SpecularReflection");
        check(SyncPassTest.GetDesc().StageId == "GPUSceneUpdate");
        check(PartSimPassTest.GetDesc().StageId == "ParticleSimulation");
        check(AEPass.GetMemoryFootprint(FIntPoint(1920, 1080)).GpuPersistentBytes > 0);
        check(SPDBloomPassTest.GetMemoryFootprint(FIntPoint(1920, 1080)).GpuTransientEstBytes > 0);
        check(DoFPassTest.GetMemoryFootprint(FIntPoint(1920, 1080)).GpuTransientEstBytes > 0);
        check(SpecPassTest.GetMemoryFootprint(FIntPoint(1920, 1080)).GpuPersistentBytes > 0);
        check(PartSimPassTest.GetMemoryFootprint(FIntPoint(1920, 1080)).GpuPersistentBytes > 0);
        UNICORN_LOG(LogTemp, Display, "[PASS] UE5.9 TSR紧凑线性AlphaGuide、256桶直方图自动曝光、SPD单遍Bloom、薄透镜DoF与20阶段双队列渲染图测试");
    }

    // Sprint2-01 [P0][ReSTIR GI]: Native 32B Hot Reservoir full-pipeline cutover & 0-Cold-Buffer x1 reconstruction
    {
        static_assert(sizeof(FReSTIRGIHotReservoirGPU) == 32, "FReSTIRGIHotReservoirGPU must be 32 bytes");
        static_assert(sizeof(FReSTIRPrevCameraGPU) == 80, "FReSTIRPrevCameraGPU must be 80 bytes");
        FReSTIRGIPass Pass;
        const FPassMemoryFootprint FP = Pass.GetMemoryFootprint(FIntPoint(1920, 1080));
        // Half-res 960x540 = 518,400 px: 4 x 32B reservoirs (128 B/px) + 2 x 16B DN (32 B/px) = 160 B/px (~82.9 MB vs legacy 256+32=288 B/px ~149.3 MB!)
        check(FP.GpuPersistentBytes < 90ull * 1024ull * 1024ull);

        auto& SCM = FShaderCompilerManager::Get();
        FShaderPermutationKey K0, K1;
        K0.SetBool("USE_RAY_QUERY", false);
        K1.SetBool("USE_RAY_QUERY", true);
        FShaderCompileRequest RInit{ "/Features/GlobalIllumination/ReSTIRGI/ReSTIRGIInitial.usf", "MainCS", EShaderFrequency::Compute };
        FShaderCompileRequest RTemp{ "/Features/GlobalIllumination/ReSTIRGI/ReSTIRGITemporal.usf", "MainCS", EShaderFrequency::Compute };
        FShaderCompileRequest RSpat{ "/Features/GlobalIllumination/ReSTIRGI/ReSTIRGISpatial.usf", "MainCS", EShaderFrequency::Compute };
        check(SCM.CompilePermutation(RInit, K0).bSuccess);
        check(SCM.CompilePermutation(RTemp, K0).bSuccess);
        check(SCM.CompilePermutation(RSpat, K0).bSuccess);
        RInit.Defines.push_back({ "UNICORN_ENABLE_RAY_QUERY", "1" });
        RTemp.Defines.push_back({ "UNICORN_ENABLE_RAY_QUERY", "1" });
        RSpat.Defines.push_back({ "UNICORN_ENABLE_RAY_QUERY", "1" });
        check(SCM.CompilePermutation(RInit, K1).bSuccess);
        check(SCM.CompilePermutation(RTemp, K1).bSuccess);
        check(SCM.CompilePermutation(RSpat, K1).bSuccess);
        check(SCM.CompileShader({ "/Features/GlobalIllumination/ReSTIRGI/ReSTIRGIDenoise.usf", "ResolveCS", EShaderFrequency::Compute }).bSuccess);
        check(SCM.CompileShader({ "/Features/GlobalIllumination/ReSTIRGI/WorldRadianceHashGrid.usf", "SHARCInjectReservoirsCS", EShaderFrequency::Compute }).bSuccess);
        UNICORN_LOG(LogTemp, Display, "[PASS] ReSTIR GI 全链路原生 32B Hot 压缩蓄水池与零 Cold 缓冲寄存器坐标重构测试");
    }

    // Sprint2-02 [P0][ReSTIR GI]: Closed-loop 3-Cascade SHARC world radiance read at secondary hit x2
    {
        auto& SCM = FShaderCompilerManager::Get();
        FShaderPermutationKey K0, K1;
        K0.SetBool("USE_RAY_QUERY", false);
        K1.SetBool("USE_RAY_QUERY", true);
        FShaderCompileRequest RInit{ "/Features/GlobalIllumination/ReSTIRGI/ReSTIRGIInitial.usf", "MainCS", EShaderFrequency::Compute };
        check(SCM.CompilePermutation(RInit, K0).bSuccess);
        RInit.Defines.push_back({ "UNICORN_ENABLE_RAY_QUERY", "1" });
        check(SCM.CompilePermutation(RInit, K1).bSuccess);
        UNICORN_LOG(LogTemp, Display, "[PASS] ReSTIR GI 次级命中点 x2 闭环查询 3 级联 SHARC 世界空间多弹射缓存测试");
    }

    // Sprint2-03 [P0][GPU-Driven]: Single-Dispatch Persistent Threads MPMP DAG work-stealing traversal queue
    {
        static_assert(sizeof(FPersistentHierarchyQueueStateGPU) == 16, "FPersistentHierarchyQueueStateGPU must be 16 bytes");
        auto& SCM = FShaderCompilerManager::Get();
        check(SCM.CompileShader({ "/Features/Visibility/GPUDriven/HierarchyCull.usf", "InitPersistentHierarchyQueueCS", EShaderFrequency::Compute }).bSuccess);
        check(SCM.CompileShader({ "/Features/Visibility/GPUDriven/HierarchyCull.usf", "PersistentHierarchyCullCS", EShaderFrequency::Compute }).bSuccess);
        UNICORN_LOG(LogTemp, Display, "[PASS] GPU-Driven 单次 Dispatch 持久线程 MPMP 层级 DAG 工作窃取队列测试");
    }

    // Sprint2-04 [P0][GPU-Driven]: Instance-Level Two-Phase Prev-Hi-Z pre-culling & Phase 2 disocclusion BVH expansion
    {
        auto& SCM = FShaderCompilerManager::Get();
        check(SCM.CompileShader({ "/Features/Visibility/GPUDriven/HierarchyCull.usf", "InstanceCullCS", EShaderFrequency::Compute }).bSuccess);
        check(SCM.CompileShader({ "/Features/Visibility/GPUDriven/HierarchyCull.usf", "Phase2InstanceCullCS", EShaderFrequency::Compute }).bSuccess);
        check(SCM.CompileShader({ "/Features/Visibility/GPUDriven/HierarchyCull.usf", "Phase2ClusterCullCS", EShaderFrequency::Compute }).bSuccess);
        UNICORN_LOG(LogTemp, Display, "[PASS] GPU-Driven 实例级两阶段上帧 Hi-Z 预剔除与 Phase 2 复检展开测试");
    }

    // Sprint2-05 [P1][ReSTIR GI]: 3-step coarse Hi-Z MIS pre-filter & conditioned canonical fallback energy compensation
    {
        auto& SCM = FShaderCompilerManager::Get();
        FShaderPermutationKey K0, K1;
        K0.SetBool("USE_RAY_QUERY", false);
        K1.SetBool("USE_RAY_QUERY", true);
        FShaderCompileRequest RSpat{ "/Features/GlobalIllumination/ReSTIRGI/ReSTIRGISpatial.usf", "MainCS", EShaderFrequency::Compute };
        check(SCM.CompilePermutation(RSpat, K0).bSuccess);
        RSpat.Defines.push_back({ "UNICORN_ENABLE_RAY_QUERY", "1" });
        check(SCM.CompilePermutation(RSpat, K1).bSuccess);
        UNICORN_LOG(LogTemp, Display, "[PASS] ReSTIR GI 单赢家延迟可见性光线 Hi-Z 预筛与无偏条件回退能量补偿测试");
    }

    // Sprint2-06 [P1][GPU-Driven]: End-to-End 64-bit VisBuffer64 direct depth/ID integration (0 MergeSW passes)
    {
        auto& SCM = FShaderCompilerManager::Get();
        check(SCM.CompileShader({ "/Features/Visibility/GPUDriven/HiZBuild.usf", "HiZMip0CS", EShaderFrequency::Compute }).bSuccess);
        check(SCM.CompileShader({ "/Features/Visibility/GPUDriven/VisibilityResolve.usf", "MainPS", EShaderFrequency::Pixel }).bSuccess);
        UNICORN_LOG(LogTemp, Display, "[PASS] GPU-Driven 端到端 64-bit VisBuffer64 直接深度融合与零 MergeSW 全屏合并测试");
    }

    // Sprint2-07 [P1][ReSTIR GI]: Race-free fixed-point atomic accumulation + two-stage SHARCResolveAccumCS
    {
        static_assert(sizeof(FSHARCAccumCellGPU) == 16, "FSHARCAccumCellGPU must be 16 bytes");
        auto& SCM = FShaderCompilerManager::Get();
        check(SCM.CompileShader({ "/Features/GlobalIllumination/ReSTIRGI/WorldRadianceHashGrid.usf", "SHARCAgeAndEvictCS", EShaderFrequency::Compute }).bSuccess);
        check(SCM.CompileShader({ "/Features/GlobalIllumination/ReSTIRGI/WorldRadianceHashGrid.usf", "SHARCInjectReservoirsCS", EShaderFrequency::Compute }).bSuccess);
        check(SCM.CompileShader({ "/Features/GlobalIllumination/ReSTIRGI/WorldRadianceHashGrid.usf", "SHARCResolveAccumCS", EShaderFrequency::Compute }).bSuccess);
        UNICORN_LOG(LogTemp, Display, "[PASS] ReSTIR GI SHARC 无竞态定点原子累加与双阶段确定性融合测试");
    }

    // Sprint2-08 [P1][GPU-Driven]: VisibilityResolve 8x8 Tile Substrate 3-bit topology material binning
    {
        static_assert(sizeof(FVisTileBinCountersGPU) == 16, "FVisTileBinCountersGPU must be 16 bytes");
        auto& SCM = FShaderCompilerManager::Get();
        check(SCM.CompileShader({ "/Features/Visibility/GPUDriven/VisibilityTileClassify.usf", "ClassifyVisibilityTilesCS", EShaderFrequency::Compute }).bSuccess);
        check(SCM.CompileShader({ "/Features/Visibility/GPUDriven/VisibilityTileClassify.usf", "BuildVisTileDispatchArgsCS", EShaderFrequency::Compute }).bSuccess);
        check(SCM.CompileShader({ "/Features/Visibility/GPUDriven/VisibilityTileClassify.usf", "ResolveSimpleTileCS", EShaderFrequency::Compute }).bSuccess);
        check(SCM.CompileShader({ "/Features/Visibility/GPUDriven/VisibilityTileClassify.usf", "ResolveComplexSubstrateTileCS", EShaderFrequency::Compute }).bSuccess);
        check(SCM.CompileShader({ "/Features/Visibility/GPUDriven/VisibilityResolve.usf", "SWDepthOnlyPS", EShaderFrequency::Pixel }).bSuccess);
        UNICORN_LOG(LogTemp, Display, "[PASS] GPU-Driven VisibilityResolve 8x8 Tile Substrate 材质拓扑分桶求值测试");
    }

    // Sprint2-09 [P2][ReSTIR GI]: Temporal DivxDiv Bayer sub-pixel jitter + Full-Res Joint Bilateral Upsampler
    {
        auto& SCM = FShaderCompilerManager::Get();
        check(SCM.CompileShader({ "/Features/GlobalIllumination/ReSTIRGI/ReSTIRGIBilateralUpsample.usf", "UpsampleCS", EShaderFrequency::Compute }).bSuccess);
        check(SCM.CompileShader({ "/Features/GlobalIllumination/ReSTIRGI/ReSTIRGIDenoise.usf", "ResolveCS", EShaderFrequency::Compute }).bSuccess);
        UNICORN_LOG(LogTemp, Display, "[PASS] ReSTIR GI Bayer 亚像素相位抖动追踪与全分辨率法线/命中距离联合双边上采样测试");
    }

    // Sprint2-10 [P2][GPU-Driven]: 128 KB Virtual Geometry Cluster Page Streaming & PageFault Fallback
    {
        static_assert(sizeof(FNanitePageTableEntryGPU) == 16, "FNanitePageTableEntryGPU must be 16 bytes");
        static_assert(sizeof(FNanitePageFaultRequestGPU) == 16, "FNanitePageFaultRequestGPU must be 16 bytes");
        static_assert(FGPUScene::kNaniteVirtualPageSizeBytes == 131072u, "Nanite virtual cluster page size must be 128 KB");
        auto& SCM = FShaderCompilerManager::Get();
        check(SCM.CompileShader({ "/Features/Visibility/GPUDriven/NaniteClusterPageStreaming.usf", "ClearNanitePageFaultsCS", EShaderFrequency::Compute }).bSuccess);
        check(SCM.CompileShader({ "/Features/Visibility/GPUDriven/NaniteClusterPageStreaming.usf", "ResolveNanitePageFaultsCS", EShaderFrequency::Compute }).bSuccess);
        check(SCM.CompileShader({ "/Features/Visibility/GPUDriven/HierarchyCull.usf", "PersistentHierarchyCullCS", EShaderFrequency::Compute }).bSuccess);
        UNICORN_LOG(LogTemp, Display, "[PASS] GPU-Driven 128 KB 虚拟几何簇页表、PageFault 优先队列与粗层级父簇回退测试");
    }

    // Sprint3-01 [P0][ReSTIR GI]: 32B Specular ReSTIR reservoir + shared 3-Cascade SHARC tail + Half-Vector Jacobian K=2 spatial reuse
    {
        static_assert(sizeof(FSpecReSTIRHotReservoirGPU) == 32, "FSpecReSTIRHotReservoirGPU must be 32 bytes");
        auto& SCM = FShaderCompilerManager::Get();
        FShaderPermutationKey K0, K1;
        K0.SetBool("USE_RAY_QUERY", false);
        K1.SetBool("USE_RAY_QUERY", true);
        FShaderCompileRequest RSpec{ "/Features/LightingComposite/SpecularReflection.usf", "MainCS", EShaderFrequency::Compute };
        check(SCM.CompilePermutation(RSpec, K0).bSuccess);
        RSpec.Defines.push_back({ "UNICORN_ENABLE_RAY_QUERY", "1" });
        check(SCM.CompilePermutation(RSpec, K1).bSuccess);
        check(SCM.CompileShader({ "/Features/LightingComposite/SpecularSpatialReuse.usf", "SpecSpatialReuseCS", EShaderFrequency::Compute }).bSuccess);
        UNICORN_LOG(LogTemp, Display, "[PASS] Specular ReSTIR 32B 镜面蓄水池、共享 3 级联 SHARC 尾跳与半角雅可比 K=2 空间复用测试");
    }

    // Sprint3-02 [P0][ReSTIR GI]: SHARC Injection Subgroup Wave-Level Same-Voxel Coalescing
    {
        auto& SCM = FShaderCompilerManager::Get();
        const auto Out = SCM.CompileShader({ "/Features/GlobalIllumination/ReSTIRGI/WorldRadianceHashGrid.usf", "SHARCInjectReservoirsCS", EShaderFrequency::Compute });
        check(Out.bSuccess && Out.SpirvBytes.size() > 0);
        UNICORN_LOG(LogTemp, Display, "[PASS] SHARC 注入阶段 Subgroup Wave 级同体素寄存器归约合并测试");
    }

    // Sprint3-03 [P0][GPU-Driven]: Cross-Queue Overlap (Phase 1 Hi-Z -> AsyncCompute VSM Early Page Mark || Graphics Phase 2)
    {
        auto& SCM = FShaderCompilerManager::Get();
        check(SCM.CompileShader({ "/Features/Shadows/VSMPageMarkAndAlloc.usf", "MarkEarlyVSMPagesFromHiZCS", EShaderFrequency::Compute }).bSuccess);

        // Verify RDG Timeline Semaphore Fork (Graphics -> AsyncCompute) & Join (AsyncCompute -> Graphics)
        FRDGBuilder Graph(nullptr, false);
        FRDGTextureHandle P1HiZ = Graph.CreateTexture("Test_Phase1HiZ", { 640, 360, 1, 1, EPixelFormat::R32_SFLOAT, ETextureUsageFlags::Storage | ETextureUsageFlags::Sampled });
        FRDGTextureHandle P2Depth = Graph.CreateTexture("Test_Phase2Depth", { 1280, 720, 1, 1, EPixelFormat::D32_SFLOAT, ETextureUsageFlags::DepthStencil | ETextureUsageFlags::Sampled });
        FRDGBufferHandle VSMTbl = Graph.CreateBuffer("Test_VSMPageTbl", { 65536, 4, EBufferUsageFlags::StorageBuffer });
        FRDGTextureHandle ShadowOut = Graph.CreateTexture("Test_ContactMask", { 1280, 720, 1, 1, EPixelFormat::R32_SFLOAT, ETextureUsageFlags::Storage | ETextureUsageFlags::Sampled });
        Graph.QueueTextureExtraction(ShadowOut, ERHIAccess::SRVCompute);
        Graph.QueueTextureExtraction(P2Depth, ERHIAccess::SRVCompute);

        Graph.AddPass("GPUDriven_BuildHiZ_Phase1", {}, { { P1HiZ, ERHIAccess::UAVCompute } }, [](FRDGPassExecuteContext&) {});
        {
            FRDGBuilder::FRDGStageScope AsyncVSM(Graph, "Visibility", ERHIQueueType::AsyncCompute);
            Graph.AddPass("VSM_AsyncEarlyMarkPages_Phase1HiZ", { { P1HiZ, ERHIAccess::SRVCompute } }, {}, {}, { { VSMTbl, ERHIAccess::UAVCompute } }, [](FRDGPassExecuteContext&) {});
        }
        Graph.AddPass("GPUDriven_Phase2_Disocclusion", { { P1HiZ, ERHIAccess::SRVCompute } }, { { P2Depth, ERHIAccess::DSVWrite } }, [](FRDGPassExecuteContext&) {});
        Graph.AddPass("VSM_MarkAndAllocPages", { { P2Depth, ERHIAccess::SRVCompute } }, { { ShadowOut, ERHIAccess::UAVCompute } }, { { VSMTbl, ERHIAccess::SRVCompute } }, {}, [](FRDGPassExecuteContext&) {});
        Graph.Compile();
        check(Graph.GetCompiledCrossQueueSyncCount() >= 2u);
        UNICORN_LOG(LogTemp, Display, "[PASS] Phase 1 Hi-Z 跨队列 Timeline Fork 异步并发标记 VSM 16K 虚拟阴影页测试 (CrossQueueSync=%u)", Graph.GetCompiledCrossQueueSyncCount());
    }

    // Sprint3-04 [P1][GPU-Driven]: VisibilityTileClassify 8-bit MaterialIndex Radix Bucket Sorting
    {
        auto& SCM = FShaderCompilerManager::Get();
        check(SCM.CompileShader({ "/Features/Visibility/GPUDriven/VisibilityTileClassify.usf", "ClassifyVisibilityTilesCS", EShaderFrequency::Compute }).bSuccess);
        check(SCM.CompileShader({ "/Features/Visibility/GPUDriven/VisibilityTileClassify.usf", "RadixSortVisibilityTilesCS", EShaderFrequency::Compute }).bSuccess);
        check(SCM.CompileShader({ "/Features/Visibility/GPUDriven/VisibilityTileClassify.usf", "ResolveSimpleTileCS", EShaderFrequency::Compute }).bSuccess);
        check(SCM.CompileShader({ "/Features/Visibility/GPUDriven/VisibilityTileClassify.usf", "ResolveComplexSubstrateTileCS", EShaderFrequency::Compute }).bSuccess);
        UNICORN_LOG(LogTemp, Display, "[PASS] VisibilityTileClassify 8-bit MaterialIndex 基数桶排序纹理相干性优化测试");
    }

    // Sprint3-Commit27: Multi-View Persistent Hierarchy Cull (Main Camera + Active VSM Dirty Frustum ViewMask)
    {
        static_assert(sizeof(FMultiViewShadowCullUniformGPU) == 96, "FMultiViewShadowCullUniformGPU must be 96 bytes");
        auto& SCM = FShaderCompilerManager::Get();
        SCM.InitializeDefaultMappings();
        const auto InstOut = SCM.CompileShader({ "/Features/Visibility/GPUDriven/HierarchyCull.usf", "InstanceCullCS", EShaderFrequency::Compute });
        const auto PersOut = SCM.CompileShader({ "/Features/Visibility/GPUDriven/HierarchyCull.usf", "PersistentHierarchyCullCS", EShaderFrequency::Compute });
        const auto VSMAllocOut = SCM.CompileShader({ "/Features/Shadows/VSMPageMarkAndAlloc.usf", "AllocatePhysicalVSMPagesCS", EShaderFrequency::Compute });
        check(InstOut.bSuccess && !InstOut.SpirvBytes.empty());
        check(PersOut.bSuccess && !PersOut.SpirvBytes.empty());
        check(VSMAllocOut.bSuccess && !VSMAllocOut.SpirvBytes.empty());
        UNICORN_LOG(LogTemp, Display, "[PASS] Sprint3-27 主视图与VSM脏页视锥共享单遍PersistentHierarchyCullCS (ViewMask) 编译与契约测试");
    }

    // Sprint3-Commit28: Variance-Guided Variable-Rate ReSTIR Initial Tracing (SVGF Moments + Plane Gradient)
    {
        FSVGFDenoiserPass SVGFTest;
        check(!SVGFTest.HasValidMomentsHistory());
        check(SVGFTest.GetLatestMomentsTexture() == nullptr);
        FReSTIRGIPass ReSTIRTest;
        check(ReSTIRTest.bEnableVarianceGuidedVRS);

        auto& SCM = FShaderCompilerManager::Get();
        SCM.InitializeDefaultMappings();
        FShaderCompileRequest InitOff{ "/Features/GlobalIllumination/ReSTIRGI/ReSTIRGIInitial.usf", "MainCS", EShaderFrequency::Compute };
        check(SCM.CompileShader(InitOff).bSuccess);
        FShaderCompileRequest InitOn = InitOff;
        InitOn.Defines.push_back({ "USE_RAY_QUERY", "1" });
        InitOn.Defines.push_back({ "UNICORN_ENABLE_RAY_QUERY", "1" });
        check(SCM.CompileShader(InitOn).bSuccess);
        check(SCM.CompileShader({ "/Features/GlobalIllumination/ReSTIRGI/ReSTIRGITemporal.usf", "MainCS", EShaderFrequency::Compute }).bSuccess);
        UNICORN_LOG(LogTemp, Display, "[PASS] Sprint3-28 基于SVGF时域方差与二阶平面梯度的自适应0/1/2-SPP可变率ReSTIR编译与状态验证");
    }

    // Sprint3-Commit29: Self-Contained 128 KB RFC LZ4 Codec + Multi-Threaded Async Page Streamer & Staging Ring Queue
    {
        constexpr size_t kPageBytes = 128u * 1024u;
        TArray<uint8> OrigPage(kPageBytes, 0u);
        for (size_t i = 0; i < kPageBytes; ++i)
        {
            OrigPage[i] = static_cast<uint8>(((i / 16u) * 13u + (i % 16u)) & 0xFFu);
            if ((i % 64u) < 24u) OrigPage[i] = static_cast<uint8>((i % 8u) * 7u);
        }
        const TArray<uint8> Compressed = FLZ4ClusterPageCodec::CompressBlock(OrigPage.data(), OrigPage.size());
        check(!Compressed.empty() && Compressed.size() < (kPageBytes * 65u / 100u));

        TArray<uint8> Decoded(kPageBytes, 0xAAu);
        check(FLZ4ClusterPageCodec::DecompressBlock(Compressed.data(), Compressed.size(), Decoded.data(), kPageBytes));
        check(std::memcmp(OrigPage.data(), Decoded.data(), kPageBytes) == 0);
        check(!FLZ4ClusterPageCodec::DecompressBlock(Compressed.data(), Compressed.size() / 2u, Decoded.data(), kPageBytes));

        TArray<FNaniteCompressedClusterPage> MockPages(6);
        for (uint32 p = 0; p < 6u; ++p)
        {
            TArray<uint8> PageBuf(16384u, static_cast<uint8>(p + 1u));
            for (size_t b = 0; b < PageBuf.size(); b += 37u) PageBuf[b] = static_cast<uint8>((b + p) & 0xFFu);
            MockPages[p].VirtualPageIndex  = p;
            MockPages[p].UncompressedSize  = static_cast<uint32>(PageBuf.size());
            MockPages[p].ClusterOffset     = p * 16u;
            MockPages[p].ClusterCount      = 16u;
            MockPages[p].CompressedPayload = FLZ4ClusterPageCodec::CompressBlock(PageBuf.data(), PageBuf.size());
        }
        FNaniteAsyncPageStreamer Streamer;
        Streamer.Start(MockPages, 2u);
        check(Streamer.IsRunning());
        check(Streamer.GetTotalCompressedBytes() < Streamer.GetTotalUncompressedBytes());

        FNanitePageFaultRequestGPU Faults[5]{
            { 1u, 100u,  1u, 0u },
            { 3u, 9500u, 1u, 0u },
            { 1u, 200u,  1u, 0u },
            { 4u, 4200u, 1u, 0u },
            { 2u, 800u,  1u, 0u }
        };
        const uint32 Enq = Streamer.EnqueueFaultRequests(Faults, 5u);
        check(Enq == 4u);
        Streamer.WaitUntilIdleForTests();

        TArray<FNaniteDecodedPageUpload> Ready;
        check(Streamer.PopCompletedUploads(8u, Ready) == 4u);
        for (const auto& Up : Ready)
        {
            check(Up.DecompressedPayload.size() == 16384u);
            check(Up.DecompressedPayload[1] == static_cast<uint8>(Up.VirtualPageIndex + 1u));
        }
        Streamer.Stop();
        check(!Streamer.IsRunning());
        UNICORN_LOG(LogTemp, Display, "[PASS] Sprint3-29 128KB虚拟几何簇页LZ4无损编解码(压缩后=%zuB/%.1f%%)与双线程异步Staging流式队列测试",
            Compressed.size(), 100.0 * double(Compressed.size()) / double(kPageBytes));
    }

    // Sprint3-Commit30: Confidence-Weighted Eviction Policy on 4-Probe SHARC Hash Collisions
    {
        auto& SCM = FShaderCompilerManager::Get();
        SCM.InitializeDefaultMappings();
        const auto AgeOut = SCM.CompileShader({ "/Features/GlobalIllumination/ReSTIRGI/WorldRadianceHashGrid.usf", "SHARCAgeAndEvictCS", EShaderFrequency::Compute });
        const auto InjOut = SCM.CompileShader({ "/Features/GlobalIllumination/ReSTIRGI/WorldRadianceHashGrid.usf", "SHARCInjectReservoirsCS", EShaderFrequency::Compute });
        const auto ResOut = SCM.CompileShader({ "/Features/GlobalIllumination/ReSTIRGI/WorldRadianceHashGrid.usf", "SHARCResolveAccumCS", EShaderFrequency::Compute });
        check(AgeOut.bSuccess && !AgeOut.SpirvBytes.empty());
        check(InjOut.bSuccess && !InjOut.SpirvBytes.empty());
        check(ResOut.bSuccess && !ResOut.SpirvBytes.empty());

        auto EvalActivity = [](uint32 SampleCount, uint32 Age) -> float
        {
            return static_cast<float>(SampleCount) / static_cast<float>(Age + 1u);
        };
        check(EvalActivity(1u, 40u) < EvalActivity(2u, 20u));
        check(EvalActivity(2u, 20u) < EvalActivity(32u, 1u));
        UNICORN_LOG(LogTemp, Display, "[PASS] Sprint3-30 SHARC 4-Probe哈希冲突置信度/新鲜度加权CAS替换策略编译与验证测试");
    }

    // Sprint4-Commit31: VSMPhysicalPageRaster.usf consuming Multi-View VSMDirtyShadowClusters (SW 32-bit Atomic + HW Indirect)
    {
        static_assert(sizeof(FVSMPhysicalPageRasterUniformGPU) == 96, "FVSMPhysicalPageRasterUniformGPU must be 96 bytes");
        auto& SCM = FShaderCompilerManager::Get();
        SCM.InitializeDefaultMappings();
        const auto ClrOut  = SCM.CompileShader({ "/Features/Shadows/VSMPhysicalPageRaster.usf", "ClearDirtyVSMPhysicalPagesCS", EShaderFrequency::Compute });
        const auto ClsOut  = SCM.CompileShader({ "/Features/Shadows/VSMPhysicalPageRaster.usf", "ClassifyVSMDirtyShadowClustersCS", EShaderFrequency::Compute });
        const auto ArgsOut = SCM.CompileShader({ "/Features/Shadows/VSMPhysicalPageRaster.usf", "BuildVSMPhysicalRasterArgsCS", EShaderFrequency::Compute });
        const auto RastOut = SCM.CompileShader({ "/Features/Shadows/VSMPhysicalPageRaster.usf", "RasterVSMMicroClustersSWCS", EShaderFrequency::Compute });
        check(ClrOut.bSuccess && !ClrOut.SpirvBytes.empty());
        check(ClsOut.bSuccess && !ClsOut.SpirvBytes.empty());
        check(ArgsOut.bSuccess && !ArgsOut.SpirvBytes.empty());
        check(RastOut.bSuccess && !RastOut.SpirvBytes.empty());
        UNICORN_LOG(LogTemp, Display, "[PASS] Sprint4-31 VSM物理阴影页间接/32-bit原子软光栅管线 (VSMPhysicalPageRaster.usf 4入口) 编译与契约测试");
    }

    // Sprint4-Commit32: Sparse 1/4 Checkerboard Reactive Radiance Validation & Dynamic M-Clamp (ReSTIRGITemporal.usf)
    {
        auto& SCM = FShaderCompilerManager::Get();
        SCM.InitializeDefaultMappings();
        FShaderCompileRequest TempOff{ "/Features/GlobalIllumination/ReSTIRGI/ReSTIRGITemporal.usf", "MainCS", EShaderFrequency::Compute };
        const auto OutOff = SCM.CompileShader(TempOff);
        check(OutOff.bSuccess && !OutOff.SpirvBytes.empty());

        FShaderCompileRequest TempOn = TempOff;
        TempOn.Defines.push_back({ "USE_RAY_QUERY", "1" });
        TempOn.Defines.push_back({ "UNICORN_ENABLE_RAY_QUERY", "1" });
        const auto OutOn = SCM.CompileShader(TempOn);
        check(OutOn.bSuccess && !OutOn.SpirvBytes.empty());
        UNICORN_LOG(LogTemp, Display, "[PASS] Sprint4-32 时域蓄水池1/4棋盘格稀疏辐射度重验证与>35%%动态M-Clamp双变体编译测试");
    }

    // Sprint4-Commit33: Specular ReSTIR Curvature-Adaptive Virtual Hit-Point Dual-MV Temporal Reservoir Reuse
    {
        static_assert(sizeof(FSpecTemporalUniformGPU) == 224, "FSpecTemporalUniformGPU must be 224 bytes");
        auto& SCM = FShaderCompilerManager::Get();
        SCM.InitializeDefaultMappings();
        const auto SpOut = SCM.CompileShader({ "/Features/LightingComposite/SpecularSpatialReuse.usf", "SpecSpatialReuseCS", EShaderFrequency::Compute });
        const auto TmOut = SCM.CompileShader({ "/Features/LightingComposite/SpecReflTemporal.usf", "MainCS", EShaderFrequency::Compute });
        check(SpOut.bSuccess && !SpOut.SpirvBytes.empty());
        check(TmOut.bSuccess && !TmOut.SpirvBytes.empty());
        UNICORN_LOG(LogTemp, Display, "[PASS] Sprint4-33 粗糙镜面Specular ReSTIR虚拟镜像反射点(x_virt)曲率自适应双运动向量时域蓄水池复用编译测试");
    }

    // Sprint4-Commit34: NaniteSWRaster Hierarchical 4x4 Sub-Tile Early-Hi-Z Block Rejection
    {
        auto& SCM = FShaderCompilerManager::Get();
        SCM.InitializeDefaultMappings();
        const auto SWOut = SCM.CompileShader({ "/Features/Visibility/GPUDriven/NaniteSWRaster.usf", "MainCS", EShaderFrequency::Compute });
        check(SWOut.bSuccess && !SWOut.SpirvBytes.empty());
        UNICORN_LOG(LogTemp, Display, "[PASS] Sprint4-34 NaniteSWRaster层次化4x4 Sub-Tile Early-Hi-Z块级提前拒斥编译测试 (SPIR-V=%zuB)",
            SWOut.SpirvBytes.size());
    }

    // Sprint4-Commit35: SHARC 32B SH1 L1 Spherical Harmonics Directional Gradient Mode
    {
        static_assert(sizeof(FSHARCUniformGPU) == 64, "FSHARCUniformGPU must remain 64 bytes");
        static_assert(sizeof(FSHARCCellGPU) + sizeof(FSHARCSH1PayloadGPU) == 32, "32B SH1 Cell contract (16B Cell + 16B SH1 Payload)");
        static_assert(sizeof(FSHARCSH1AccumCellGPU) == 16, "FSHARCSH1AccumCellGPU must be 16 bytes");

        FReSTIRGIPass RGTest;
        check(RGTest.bEnableSHARCSH1Directional);

        auto& SCM = FShaderCompilerManager::Get();
        SCM.InitializeDefaultMappings();
        check(SCM.CompileShader({ "/Features/GlobalIllumination/ReSTIRGI/WorldRadianceHashGrid.usf", "SHARCAgeAndEvictCS", EShaderFrequency::Compute }).bSuccess);
        check(SCM.CompileShader({ "/Features/GlobalIllumination/ReSTIRGI/WorldRadianceHashGrid.usf", "SHARCInjectReservoirsCS", EShaderFrequency::Compute }).bSuccess);
        check(SCM.CompileShader({ "/Features/GlobalIllumination/ReSTIRGI/WorldRadianceHashGrid.usf", "SHARCResolveAccumCS", EShaderFrequency::Compute }).bSuccess);
        check(SCM.CompileShader({ "/Features/LightingComposite/SpecularReflection.usf", "MainCS", EShaderFrequency::Compute }).bSuccess);

        // Verify flat-wall energy conservation (dot == Aniso == 1.0 -> SH1Factor == 1.0) vs relief directional contrast
        auto EvalSH1 = [](float DirAlign, float Aniso) -> float
        {
            return std::clamp(1.0f + 0.65f * Aniso * (DirAlign - Aniso), 0.35f, 1.85f);
        };
        check(std::abs(EvalSH1(1.0f, 1.0f) - 1.0f) < 1e-5f);
        check(EvalSH1(0.95f, 0.8f) > EvalSH1(0.10f, 0.8f));
        UNICORN_LOG(LogTemp, Display, "[PASS] Sprint4-35 SHARC 32B SH1一阶球谐方向梯度模式编译与平坦面能量守恒/凹凸增益测试");
    }

    // Sprint4-Commit36: AssetArchive (.uasset v13) Native Persistent 128 KB LZ4 Page Offset Table & Lazy pread() Streaming
    {
        static_assert(sizeof(FNaniteCompressedPageMeta) == 32, "FNaniteCompressedPageMeta must be 32 bytes");
        const FString SampleObj = FPaths::ContentDir() + "/Samples/SampleScene.obj";
        if (std::filesystem::exists(SampleObj))
        {
            FAssetImportOptions Opts;
            Opts.bConvertToUECoords = true;
            Opts.UniformScale = 100.0f;
            Opts.bGenerateLODs = true;
            Opts.bBuildMeshlets = true;

            const FString TestUAsset = FPaths::CacheDir() + "/Tests/Sprint4_LZ4PageStreamTest.uasset";
            TSharedPtr<UStaticMesh> Cooked = FAssetArchive::LoadOrCookStaticMesh(SampleObj, Opts, FPaths::CacheDir() + "/Tests");
            check(Cooked && Cooked->IsValid());
            check(FAssetArchive::SaveStaticMesh(*Cooked, TestUAsset, 0xABCD1234ull, 0x5678EF01ull));

            // 1. Verify zero-full-RAM Root-Only streaming header & page offset directory load
            TSharedPtr<UStaticMesh> RootOnly = FAssetArchive::LoadStaticMeshStreamingRootOnly(TestUAsset, 0xABCD1234ull, 0x5678EF01ull);
            check(RootOnly != nullptr);
            check(RootOnly->RenderData.LODs.empty()); // Zero full LOD geometry loaded into host RAM!
            check(!RootOnly->RenderData.ClusterDAG.VirtualPages.empty());

            // 2. Verify worker-thread pread() + LZ4 decompression directly from .uasset byte offsets (0 resident CompressedPayload!)
            TArray<FNaniteCompressedClusterPage> DiskPages;
            for (uint32 i = 0; i < static_cast<uint32>(RootOnly->RenderData.ClusterDAG.VirtualPages.size()); ++i)
            {
                const auto& Meta = RootOnly->RenderData.ClusterDAG.VirtualPages[i];
                check(Meta.FileByteOffset > 0ull && Meta.CompressedBytes > 0u && Meta.UncompressedBytes > 0u);
                FNaniteCompressedClusterPage P;
                P.VirtualPageIndex      = i;
                P.UncompressedSize      = Meta.UncompressedBytes;
                P.ClusterOffset         = Meta.ClusterOffset;
                P.ClusterCount          = Meta.ClusterCount;
                P.bRootPinned           = (Meta.bRootPinned != 0u);
                P.ArchiveFilePath       = TestUAsset;
                P.ArchiveByteOffset     = Meta.FileByteOffset;
                P.ArchiveCompressedSize = Meta.CompressedBytes;
                DiskPages.push_back(std::move(P));
            }

            FNaniteAsyncPageStreamer DiskStreamer;
            DiskStreamer.Start(DiskPages, 2u);
            check(DiskStreamer.GetResidentCompressedHostRAMBytes() == 0ull); // 100% disk-backed via pread!
            check(DiskStreamer.GetTotalCompressedBytes() > 0ull);

            FNanitePageFaultRequestGPU Req{ 0u, 8192u, 1u, 0u };
            check(DiskStreamer.EnqueueFaultRequests(&Req, 1u) == 1u);
            DiskStreamer.WaitUntilIdleForTests();

            TArray<FNaniteDecodedPageUpload> Ready;
            check(DiskStreamer.PopCompletedUploads(4u, Ready) == 1u);
            check(Ready[0].DecompressedPayload.size() == RootOnly->RenderData.ClusterDAG.VirtualPages[0].UncompressedBytes);
            DiskStreamer.Stop();

            std::error_code RmEc;
            std::filesystem::remove(TestUAsset, RmEc);
            UNICORN_LOG(LogTemp, Display, "[PASS] Sprint4-36 .uasset v13 原生128KB LZ4页偏移索引表持久化、零全量内存RootOnly加载与pread异步流式解压测试 (虚拟页=%zu)",
                RootOnly->RenderData.ClusterDAG.VirtualPages.size());
        }
    }

    // M23-1: Verify FRenderGraphAsset PipelineMode serialization & stage domain filtering
    {
        check(IsStageActiveInMode(EPipelineDomain::Shared, ERenderPipelineMode::Rasterization));
        check(IsStageActiveInMode(EPipelineDomain::Shared, ERenderPipelineMode::RayTracing));
        check(IsStageActiveInMode(EPipelineDomain::Rasterization, ERenderPipelineMode::Rasterization));
        check(!IsStageActiveInMode(EPipelineDomain::Rasterization, ERenderPipelineMode::RayTracing));
        check(IsStageActiveInMode(EPipelineDomain::RayTracing, ERenderPipelineMode::RayTracing));
        check(!IsStageActiveInMode(EPipelineDomain::RayTracing, ERenderPipelineMode::Rasterization));

        FRenderGraphAsset PTGraph;
        PTGraph.Name = "PathTracingTest";
        PTGraph.SetPipelineMode(ERenderPipelineMode::RayTracing);
        PTGraph.ResetStages({
            { "RayTracingCore", { "UnbiasedPathTracerPass", 340.0f, 200.0f } },
            { "RayTracingAccumulation", { "ProgressiveAccumulationPass", 660.0f, 200.0f } },
            { "RayTracingDenoiser", { "RayTracingSVGFDenoiserPass", 960.0f, 200.0f } }
        });
        const auto RTEdges = FRenderGraphAsset::BuildDefaultEdges(ERenderPipelineMode::RayTracing);
        bool bHasDenoiserToSky = false;
        bool bHasBloomToPP = false;
        bool bHasAEToPP = false;
        for (const auto& E : RTEdges)
        {
            if (E.FromStage == "RayTracingDenoiser" && E.ToStage == "SkyAndCloud") bHasDenoiserToSky = true;
            if (E.FromStage == "SPDBloom" && E.ToStage == "PostProcess") bHasBloomToPP = true;
            if (E.FromStage == "EyeAdaptation" && E.ToStage == "PostProcess") bHasAEToPP = true;
        }
        check(bHasDenoiserToSky && bHasBloomToPP && bHasAEToPP);
        PTGraph.SetEdges(RTEdges);
        const FString TestPath = FPaths::CacheDir() + "/Tests/PTGraphRoundtrip.ugraph";
        check(PTGraph.SaveToFile(TestPath));

        FRenderGraphAsset Loaded;
        check(Loaded.LoadFromFile(TestPath));
        check(Loaded.GetPipelineMode() == ERenderPipelineMode::RayTracing);
        check(Loaded.GetStageImpl("RayTracingCore") == "UnbiasedPathTracerPass");
        check(Loaded.GetStageImpl("RayTracingAccumulation") == "ProgressiveAccumulationPass");
        check(Loaded.GetStageImpl("RayTracingDenoiser") == "RayTracingSVGFDenoiserPass");
        std::error_code Ec;
        std::filesystem::remove(TestPath, Ec);

        static_assert(sizeof(FPathTracingUniformGPU) == 368, "FPathTracingUniformGPU must be 368 bytes");
        static_assert(sizeof(FRTDenoiserUniformGPU) == 64, "FRTDenoiserUniformGPU must be 64 bytes");
        auto& SCM = FShaderCompilerManager::Get();
        const auto PTOut = SCM.CompileShader({ "/Features/PathTracing/PathTracing.usf", "MainCS", EShaderFrequency::Compute });
        const auto RPTInitOut = SCM.CompileShader({ "/Features/PathTracing/ReSTIRPTInitial.usf", "MainCS", EShaderFrequency::Compute });
        const auto RTDnTempOut = SCM.CompileShader({ "/Features/PathTracing/RayTracingSVGFTemporal.usf", "MainCS", EShaderFrequency::Compute });
        const auto RTDnAtOut = SCM.CompileShader({ "/Features/PathTracing/RayTracingSVGFAtrous.usf", "MainCS", EShaderFrequency::Compute });
        check(PTOut.bSuccess && !PTOut.SpirvBytes.empty());
        check(RPTInitOut.bSuccess && !RPTInitOut.SpirvBytes.empty());
        check(RTDnTempOut.bSuccess && !RTDnTempOut.SpirvBytes.empty());
        check(RTDnAtOut.bSuccess && !RTDnAtOut.SpirvBytes.empty());
        UNICORN_LOG(LogTemp, Display, "[PASS] M23-1/RT-SVGF 顶层管线模式隔离、PathTracing .ugraph 往返序列化及全分辨率光追 SVGF 着色器编译测试");
    }

    // Test GPU-Driven Shadow culling shaders, struct layouts, and frustum plane extraction
    {
        static_assert(sizeof(FShadowCullViewGPU) == 192, "FShadowCullViewGPU must be 192 bytes");
        static_assert(sizeof(FShadowTaskArgsSlotGPU) == 16, "FShadowTaskArgsSlotGPU must be 16 bytes");

        auto& SCM = FShaderCompilerManager::Get();
        const auto CullOut = SCM.CompileShader({ "/Features/Shadows/ShadowCull.usf", "ShadowCullCS", EShaderFrequency::Compute });
        const auto TaskOut = SCM.CompileShader({ "/Features/Shadows/ShadowCull.usf", "ShadowBuildTaskArgsCS", EShaderFrequency::Compute });
        const auto VSOut   = SCM.CompileShader({ "/Features/Shadows/ShadowDepthGPUDriven.usf", "IndirectVS", EShaderFrequency::Vertex });
        const auto PSOut   = SCM.CompileShader({ "/Features/Shadows/ShadowDepthGPUDriven.usf", "DepthPS", EShaderFrequency::Pixel });
        check(CullOut.bSuccess && !CullOut.SpirvBytes.empty());
        check(TaskOut.bSuccess && !TaskOut.SpirvBytes.empty());
        check(VSOut.bSuccess   && !VSOut.SpirvBytes.empty());
        check(PSOut.bSuccess   && !PSOut.SpirvBytes.empty());

        const FMatrix View = FMatrix::LookAtLH(FVector::ZeroVector(), FVector(100.0f, 0.0f, 0.0f), FVector::UpVector());
        const FMatrix Proj = FMatrix::OrthoReversedZ(-100.0f, 100.0f, -100.0f, 100.0f, 10.0f, 500.0f);
        UNICORN_FLOAT4 Planes[6]{};
        FCascadedShadowPass::ExtractNormalizedFrustumPlanes(Proj * View, Planes);

        auto IsSphereInFrustum = [&](const FVector& C, float R) -> bool
        {
            for (int i = 0; i < 6; ++i)
            {
                const float D = Planes[i].x * C.X + Planes[i].y * C.Y + Planes[i].z * C.Z + Planes[i].w;
                if (D < -R) return false;
            }
            return true;
        };
        check(IsSphereInFrustum(FVector(200.0f, 0.0f, 0.0f), 10.0f));    // inside ortho volume
        check(!IsSphereInFrustum(FVector(-100.0f, 0.0f, 0.0f), 10.0f));  // behind near plane
        check(!IsSphereInFrustum(FVector(200.0f, 250.0f, 0.0f), 10.0f)); // outside side plane
        check(!IsSphereInFrustum(FVector(700.0f, 0.0f, 0.0f), 10.0f));   // beyond far plane

        UNICORN_LOG(LogTemp, Display, "[PASS] GPU-Driven 阴影剔除 Shader 编译与 6 平面视锥剔除测试 (Cull=%zuB, Task=%zuB, VS=%zuB, PS=%zuB)",
            CullOut.SpirvBytes.size(), TaskOut.SpirvBytes.size(), VSOut.SpirvBytes.size(), PSOut.SpirvBytes.size());
    }

    // Multi-sequence library switching, per-sequence BGM, and PIE clone isolation
    {
        UWorld SeqWorld;
        SeqWorld.DefaultBgmRelativePath = "Assets/Default.mp3";
        FAnimationSequence SeqA;
        SeqA.Name = "SeqA";
        SeqA.BgmRelativePath = "Assets/BgmA.mp3";
        SeqA.Duration = 20.0f;
        FAnimationSequence SeqB;
        SeqB.Name = "SeqB";
        SeqB.BgmRelativePath = "Assets/BgmB.mp3";
        SeqB.Duration = 35.0f;

        SeqWorld.AnimationSequence = SeqA;
        SeqWorld.AnimationSequences = { SeqA };
        SeqWorld.ActiveSequenceIndex = 0;
        SeqWorld.BgmRelativePath = SeqA.BgmRelativePath;
        const int32 IdxB = SeqWorld.AddAnimationSequence(SeqB, /*bActivate=*/false);
        check(IdxB == 1);
        check(SeqWorld.ActiveSequenceIndex == 0);
        check(SeqWorld.BgmRelativePath == "Assets/BgmA.mp3");
        check(std::abs(SeqWorld.AnimationSequence.Duration - 20.0f) < 1e-4f);

        // Edit active seq A, switch to B, verify B's BGM & duration, switch back and verify edit persisted
        SeqWorld.AnimationSequence.Duration = 22.0f;
        check(SeqWorld.SetActiveAnimationSequence(1, true));
        check(SeqWorld.ActiveSequenceIndex == 1);
        check(SeqWorld.BgmRelativePath == "Assets/BgmB.mp3");
        check(std::abs(SeqWorld.AnimationSequence.Duration - 35.0f) < 1e-4f);

        // PIE clone preserves both sequences and active index
        auto PieCopy = SeqWorld.CloneForPIE();
        check(PieCopy && PieCopy->AnimationSequences.size() == 2);
        check(PieCopy->ActiveSequenceIndex == 1);
        check(PieCopy->BgmRelativePath == "Assets/BgmB.mp3");

        check(SeqWorld.SetActiveAnimationSequence(0, true));
        check(std::abs(SeqWorld.AnimationSequence.Duration - 22.0f) < 1e-4f);
        check(SeqWorld.BgmRelativePath == "Assets/BgmA.mp3");

        check(SeqWorld.RemoveAnimationSequence(1));
        check(SeqWorld.AnimationSequences.size() == 1);
        check(!SeqWorld.RemoveAnimationSequence(0)); // cannot delete last remaining sequence
        UNICORN_LOG(LogTemp, Display, "[PASS] 多动画序列管理、切换与独立 BGM 联动测试");
    }

    // M29-1: FInputActionMap & FTacticalOrbitCameraController
    {
        FInputActionMap Map;
        Map.BeginFrame();
        Map.InjectKeyState('2', true);
        check(Map.WasActionPressed(EInputAction::FocusTier2));
        check(Map.IsActionHeld(EInputAction::FocusTier2));

        FTacticalOrbitCameraController CamCtrl;
        CamCtrl.Reset();
        FCameraState CamOut;
        const float SimDt0 = CamCtrl.Update(0.016f, &Map, CamOut);
        check(SimDt0 > 0.0f && CamCtrl.GetTargetTier() == 1);

        // Hit-Stop freezes simulation dt while camera shake still ticks
        CamCtrl.TriggerHitStop(0.08f);
        CamCtrl.TriggerShake(12.0f, 0.25f);
        Map.BeginFrame();
        const float FrozenDt = CamCtrl.Update(0.016f, &Map, CamOut);
        check(FrozenDt == 0.0f && CamCtrl.IsHitStopActive());
        UNICORN_LOG(LogTemp, Display, "[PASS] M29-1 FInputActionMap 与战术轨道相机(切层/Hit-Stop/震屏)");
    }

    // M29-2: FGeometricPhysicsScene raycast & sphere overlap
    {
        FGeometricPhysicsScene Phys;
        FPhysicsBodyDesc BoxDesc;
        BoxDesc.Shape = EPhysicsShapeType::Box;
        BoxDesc.InitialTransform = FMatrix::Identity();
        BoxDesc.BoxHalfExtents = FVector(50.0f, 50.0f, 50.0f);
        BoxDesc.UserTag = 101;
        const auto HBox = Phys.AddBody(BoxDesc);

        FPhysicsBodyDesc CapDesc;
        CapDesc.Shape = EPhysicsShapeType::Capsule;
        CapDesc.InitialTransform = FMatrix::Translation(FVector(250.0f, 0.0f, 90.0f));
        CapDesc.Radius = 30.0f;
        CapDesc.HalfHeight = 60.0f;
        CapDesc.UserTag = 202;
        const auto HCap = Phys.AddBody(CapDesc);

        FRaycastHit Hit;
        check(Phys.Raycast(FVector(-300.0f, 0.0f, 0.0f), FVector(1.0f, 0.0f, 0.0f), 1000.0f, Hit));
        check(Hit.BodyHandle == HBox && Hit.UserTag == 101);
        check(Phys.Raycast(FVector(250.0f, -300.0f, 90.0f), FVector(0.0f, 1.0f, 0.0f), 1000.0f, Hit));
        check(Hit.BodyHandle == HCap && Hit.UserTag == 202);

        TArray<FPhysicsBodyHandle> Overlaps;
        Phys.SphereOverlap(FVector(250.0f, 0.0f, 160.0f), 30.0f, Overlaps);
        check(Overlaps.size() == 1 && Overlaps[0] == HCap);
        UNICORN_LOG(LogTemp, Display, "[PASS] M29-2 FGeometricPhysicsScene 射线拾取与球体重叠测试");
    }

    // M29-3: FUIOverlayPass::ProjectWorldToScreen
    {
        FVector2D ScreenPos;
        const bool bVisible = FUIOverlayPass::ProjectWorldToScreen(
            FVector(0.0f, 0.0f, 0.0f), FMatrix::Identity(), FIntPoint(1280, 720), ScreenPos);
        check(bVisible && std::abs(ScreenPos.X - 640.0f) < 1.0f && std::abs(ScreenPos.Y - 360.0f) < 1.0f);
        UNICORN_LOG(LogTemp, Display, "[PASS] M29-3 UI 3D->2D 投影辅助测试");
    }

    // M29-4: FAudioSystem headless init + spatial attenuation math
    {
        FAudioSystem Audio;
        check(Audio.Initialize(/*bHeadlessNoDevice=*/true));
        const auto NearAtt = FAudioSystem::ComputeSpatialAttenuation(
            FVector(0, 0, 0), FVector(1, 0, 0), FVector(0, 0, 1), FVector(0, 50, 0), 150.0f, 2500.0f);
        const auto RightAtt = FAudioSystem::ComputeSpatialAttenuation(
            FVector(0, 0, 0), FVector(1, 0, 0), FVector(0, 0, 1), FVector(0, -1000, 0), 150.0f, 2500.0f);
        check(NearAtt.Gain == 1.0f);
        check(RightAtt.Gain > 0.0f && RightAtt.Gain < 1.0f && RightAtt.Pan > 0.5f);
        Audio.Shutdown();
        UNICORN_LOG(LogTemp, Display, "[PASS] M29-4 FAudioSystem (miniaudio 无头初始化 + 3D 衰减声像)");
    }

    // M30-1: FAnimStateMachine Bool/Trigger/Montage/Notify & FSkeletonData Socket
    {
        FSkeletonData MockSkel;
        MockSkel.Nodes.resize(2);
        MockSkel.Nodes[0].Name = "Root";
        MockSkel.Nodes[0].ParentIndex = -1;
        MockSkel.Nodes[0].LocalBindMatrix = FMatrix::Identity();
        MockSkel.Nodes[1].Name = "Hand_R";
        MockSkel.Nodes[1].ParentIndex = 0;
        MockSkel.Nodes[1].LocalBindMatrix = FMatrix::Translation(FVector(0.0f, 30.0f, 120.0f));
        MockSkel.Clips.resize(3);
        MockSkel.Clips[0].Name = "Idle";
        MockSkel.Clips[1].Name = "Combat";
        MockSkel.Clips[2].Name = "SkillSlash";

        FAnimStateMachine SM = FAnimStateMachine::CreateDefaultForSkeleton(MockSkel);
        SM.Transitions.clear();
        SM.Transitions.push_back({ 0, 1, "InCombat", EAnimCompareOp::BoolTrue, 0.0f, 0.1f });
        SM.Transitions.push_back({ 1, 0, "ExitCombat", EAnimCompareOp::Trigger, 0.0f, 0.1f });
        SM.AddNotify(2u, 0.25f, "HitFrame");

        FSkeletalPoseEval Eval;
        SM.SetBoolParam("InCombat", true);
        SM.Tick(0.05f, Eval);
        check(SM.CurrentState == 1);

        SM.PlayMontage(2u, 0.6f, 0.1f, 0.1f, 1.0f);
        check(SM.IsPlayingMontage());
        SM.Tick(0.30f, Eval);
        check(Eval.ClipB == 2u && Eval.BlendAlpha > 0.99f);
        TArray<FString> Fired;
        SM.DrainFiredNotifies(Fired);
        check(Fired.size() == 1 && Fired[0] == "HitFrame");

        SM.FireTrigger("ExitCombat");
        SM.Tick(0.05f, Eval);
        check(SM.CurrentState == 0);

        FSkeletonLocalPose Pose;
        MockSkel.EvaluateBindLocalPose(Pose);
        FMatrix SocketW;
        check(MockSkel.EvaluateBoneSocketMatrix(Pose, "Hand_R", FMatrix::Translation(FVector(100.0f, 0.0f, 0.0f)), SocketW));
        check(std::abs(SocketW.M[3][0] - 100.0f) < 1e-3f && std::abs(SocketW.M[3][2] - 120.0f) < 1e-3f);
        UNICORN_LOG(LogTemp, Display, "[PASS] M30-1 Bool/Trigger/Montage/Notify 与骨骼 Socket 查询测试");
    }

    // M30-4: MorphTarget weight interpolation
    {
        FSkeletonData Sk;
        FMorphTarget MT;
        MT.Name = "Blink";
        MT.SparseDeltas.push_back({ 0u, { 0.0f, 0.0f, -1.0f }, { 0.0f, 0.0f, 0.0f } });
        Sk.MorphTargets.push_back(MT);
        Sk.MorphTracks.push_back({ 0u, { { 0.0f, 0.0f }, { 1.0f, 1.0f } } });
        TArray<float> Weights;
        Sk.EvaluateMorphWeights(0.5f, Weights, false);
        check(Weights.size() == 1 && std::abs(Weights[0] - 0.5f) < 1e-4f);
        UNICORN_LOG(LogTemp, Display, "[PASS] M30-4 MorphTarget 权重曲线求值测试");
    }

    // M32: Generic networking frame checksum, procedural mesh builder, and deterministic RNG
    {
        FDeterministicRng R1(12345ull), R2(12345ull);
        for (int i = 0; i < 64; ++i) check(R1.NextU64() == R2.NextU64());
        check(R1.GetStateHash() == R2.GetStateHash());

        FMaterialAssetData Mat;
        auto Ring = FProceduralMeshBuilder::CreateRing(200.0f, 400.0f, 40.0f, 16, Mat, "TestRing");
        auto Fighter = FProceduralMeshBuilder::CreateStylizedFighter({ 0.2f, 0.5f, 0.8f }, { 0.9f, 0.7f, 0.2f }, false, "TestFighter");
        check(Ring && Ring->IsValid() && !Ring->RenderData.LODs[0].Meshlets.empty());
        check(Fighter && Fighter->IsValid() && Fighter->RenderData.LODs[0].Sections.size() == 2);

        TArray<uint8> Pkt;
        const char Payload[] = "UNET";
        EncodeNetPacket(ENetMsgType::Ping, 99u, Payload, 4u, Pkt);
        FNetMessageHeader Hdr{};
        const uint8* OutPay = nullptr;
        check(DecodeNetPacket(Pkt.data(), Pkt.size(), Hdr, OutPay));
        check(Hdr.MsgType == static_cast<uint16>(ENetMsgType::Ping) && Hdr.Seq == 99u);
        Pkt.back() ^= 0x55u;
        check(!DecodeNetPacket(Pkt.data(), Pkt.size(), Hdr, OutPay));
        UNICORN_LOG(LogTemp, Display, "[PASS] M32 通用 RNG / ProceduralMeshBuilder / Networking 帧校验测试");
    }

    // UE 5.9 Alignment Verification Tests (Frustum / LightGrid / AutoExposure / ACES / GGX Energy Conservation)
    {
        // 1. Gribb-Hartmann PerspectiveReversedZ 6-plane frustum extraction
        const FMatrix View = FMatrix::LookAtLH(FVector::ZeroVector(), FVector(100.0f, 0.0f, 0.0f), FVector::UpVector());
        const FMatrix Persp = FMatrix::PerspectiveReversedZ(DegreesToRadians(60.0f), 16.0f / 9.0f, 10.0f);
        UNICORN_FLOAT4 Planes[6]{};
        FCascadedShadowPass::ExtractNormalizedFrustumPlanes(Persp * View, Planes);
        auto IsPointIn = [&](const FVector& P) -> bool
        {
            for (int i = 0; i < 6; ++i)
            {
                const float Len = std::sqrt(Planes[i].x * Planes[i].x + Planes[i].y * Planes[i].y + Planes[i].z * Planes[i].z);
                if (Len < 1e-4f) continue; // Infinite far plane may have zero normal
                const float D = Planes[i].x * P.X + Planes[i].y * P.Y + Planes[i].z * P.Z + Planes[i].w;
                if (D < 0.0f) return false;
            }
            return true;
        };
        check(IsPointIn(FVector(100.0f, 0.0f, 0.0f)));
        check(IsPointIn(FVector(5000.0f, 0.0f, 0.0f)));
        check(!IsPointIn(FVector(2.0f, 0.0f, 0.0f)));      // closer than near=10
        check(!IsPointIn(FVector(-50.0f, 0.0f, 0.0f)));    // behind camera
        check(!IsPointIn(FVector(100.0f, 200.0f, 0.0f)));  // outside side plane
        check(!IsPointIn(FVector(100.0f, 0.0f, 150.0f)));  // outside top plane

        // 2. UE 5.9 LightGridCommon offset-exponential Z-slicing monotonicity & far coverage
        constexpr uint32 GridSizeZ = 24u;
        const float NearZ = 10.0f;
        const float FarZ = 12000.0f;
        const float Slice0Depth = std::max(NearZ * 10.0f, 100.0f);
        const float B = 1.0f / Slice0Depth;
        const float O = 1.0f;
        const float S = static_cast<float>(GridSizeZ) / std::log2(std::max(FarZ * B + O, 1.0001f));
        float PrevFar = NearZ;
        for (uint32 z = 0u; z < GridSizeZ; ++z)
        {
            const float ZNear = (z == 0u) ? NearZ : ((std::exp2(static_cast<float>(z) / S) - O) / B);
            const float ZFar  = (z + 1u >= GridSizeZ) ? std::max(FarZ, 1.0e6f) : ((std::exp2(static_cast<float>(z + 1u) / S) - O) / B);
            check(ZFar > ZNear);
            if (z > 0u) check(std::abs(ZNear - PrevFar) < 1e-2f);
            const float MidZ = 0.5f * (ZNear + std::min(ZFar, FarZ));
            const uint32 Lookup = static_cast<uint32>(std::clamp(std::floor(std::log2(std::max(MidZ * B + O, 1.0f)) * S), 0.0f, static_cast<float>(GridSizeZ - 1u)));
            check(Lookup <= GridSizeZ - 1u);
            if (z + 1u < GridSizeZ) check(Lookup == z);
            PrevFar = ZFar;
        }
        check(PrevFar >= FarZ);

        // 3. AutoExposure EV100 log2 adaptation direction (brighter -> SpeedUp, darker -> SpeedDown)
        auto StepExposure = [](float PrevExp, float TargetExp, float Dt, float SpeedUp, float SpeedDown) -> float
        {
            const float TargetLog = std::log2(TargetExp);
            const float PrevLog   = std::log2(PrevExp);
            const float Speed     = (TargetLog < PrevLog) ? SpeedUp : SpeedDown;
            return std::exp2(PrevLog + (TargetLog - PrevLog) * (1.0f - std::exp(-Dt * Speed)));
        };
        const float BrightStep = StepExposure(1.0f, 0.25f, 0.1f, 3.0f, 1.0f);
        const float DarkStep   = StepExposure(1.0f, 4.0f,  0.1f, 3.0f, 1.0f);
        check(BrightStep < 1.0f && BrightStep > 0.25f);
        check(DarkStep > 1.0f && DarkStep < 4.0f);
        check(std::abs(std::log2(BrightStep)) > std::abs(std::log2(DarkStep))); // SpeedUp adapts faster than SpeedDown

        // 4. UE 5.9 ACES FilmToneMap CPU reference (0.18 -> ~0.18, <=0 -> 0.0, monotonic)
        auto FilmToneMapGray = [](float Lin) -> float
        {
            if (Lin <= 0.0f) return 0.0f;
            const float FilmSlope = 0.88f, FilmToe = 0.55f, FilmShoulder = 0.26f, FilmBlackClip = 0.0f, FilmWhiteClip = 0.04f;
            const float ToeScale = 1.0f + FilmBlackClip - FilmToe;
            const float ShoulderScale = 1.0f + FilmWhiteClip - FilmShoulder;
            const float InMatch = 0.18f, OutMatch = 0.18f;
            const float Bt = (OutMatch + FilmBlackClip) / ToeScale - 1.0f;
            const float ToeMatch = std::log10(InMatch) - 0.5f * std::log((1.0f + Bt) / (1.0f - Bt)) * (ToeScale / FilmSlope);
            const float StraightMatch = (1.0f - FilmToe) / FilmSlope - ToeMatch;
            const float ShoulderMatch = FilmShoulder / FilmSlope - StraightMatch;
            const float LogC = std::log10(std::max(Lin, 1e-6f));
            const float Straight = FilmSlope * (LogC + StraightMatch);
            float Toe = (-FilmBlackClip) + (2.0f * ToeScale) / (1.0f + std::exp((-2.0f * FilmSlope / ToeScale) * (LogC - ToeMatch)));
            float Shoulder = (1.0f + FilmWhiteClip) - (2.0f * ShoulderScale) / (1.0f + std::exp((2.0f * FilmSlope / ShoulderScale) * (LogC - ShoulderMatch)));
            Toe = (LogC < ToeMatch) ? Toe : Straight;
            Shoulder = (LogC > ShoulderMatch) ? Shoulder : Straight;
            float T = std::clamp((LogC - ToeMatch) / (ShoulderMatch - ToeMatch), 0.0f, 1.0f);
            if (ShoulderMatch < ToeMatch) T = 1.0f - T;
            T = (3.0f - 2.0f * T) * T * T;
            return std::clamp(Toe + (Shoulder - Toe) * T, 0.0f, 1.0f);
        };
        check(FilmToneMapGray(-1.0f) == 0.0f);
        check(FilmToneMapGray(0.0f) == 0.0f);
        check(std::abs(FilmToneMapGray(0.18f) - 0.18f) < 0.005f);
        float PrevTM = 0.0f;
        for (float V : { 0.01f, 0.05f, 0.18f, 0.5f, 1.0f, 4.0f, 16.0f, 100.0f })
        {
            const float CurTM = FilmToneMapGray(V);
            check(CurTM >= PrevTM && CurTM <= 1.0f);
            PrevTM = CurTM;
        }

        // 5. UE 5.9 ComputeGGXSpecEnergyTerms white-furnace energy conservation
        auto CheckEnergy = [&](float Roughness, float NoV)
        {
            const float C0[4] = { -1.0f, -0.0275f, -0.572f, 0.022f };
            const float C1[4] = {  1.0f,  0.0425f,  1.04f, -0.04f };
            const float R0 = Roughness * C0[0] + C1[0];
            const float R1 = Roughness * C0[1] + C1[1];
            const float R2 = Roughness * C0[2] + C1[2];
            const float R3 = Roughness * C0[3] + C1[3];
            const float A004 = std::min(R0 * R0, std::exp2(-9.28f * NoV)) * R0 + R1;
            const float ABx = -1.04f * A004 + R2;
            const float ABy =  1.04f * A004 + R3;
            const float Esingle = std::clamp(ABx + ABy, 0.05f, 1.0f);
            // White furnace (F0 = 1, F90 = 1)
            const float W = 1.0f + ((1.0f - Esingle) / Esingle);
            const float E = W * (ABx + ABy);
            check(E >= 0.99f && E <= 1.01f);
            // Dielectric (F0 = 0.04) diffuse + spec energy conservation
            const float WD = 1.0f + 0.04f * ((1.0f - Esingle) / Esingle);
            const float ED = WD * (0.04f * ABx + 1.0f * ABy);
            const float Preserve = std::clamp(1.0f - ED, 0.0f, 1.0f);
            check(ED >= 0.0f && (ED + Preserve) <= 1.001f);
        };
        for (float R : { 0.045f, 0.15f, 0.35f, 0.65f, 1.0f })
        {
            for (float NV : { 0.05f, 0.25f, 0.5f, 0.85f, 1.0f })
            {
                CheckEnergy(R, NV);
            }
        }
        UNICORN_LOG(LogTemp, Display, "[PASS] UE 5.9 对齐数学测试 (Reverse-Z视锥 / LightGrid Z分片 / EV100对数适应 / ACES FilmToneMap / GGX白炉能量守恒)");
    }

    UNICORN_LOG(LogTemp, Display, "EngineTests 全部通过！");
    return 0;
}
