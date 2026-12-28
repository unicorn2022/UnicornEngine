#include "Engine.h"
#include "HAL/TaskGraph.h"
#include "Localization/LocalizationManager.h"
#include "ShaderCompiler.h"
#include "Misc/Paths.h"

#include <SDL.h>
#include <SDL_syswm.h>
#include <SDL_vulkan.h>
#include <windows.h>

float UEngine::GetWindowDpiScale() const
{
#ifdef _WIN32
    if (Window)
    {
        SDL_SysWMinfo WmInfo{};
        SDL_VERSION(&WmInfo.version);
        if (SDL_GetWindowWMInfo(Window, &WmInfo) && WmInfo.subsystem == SDL_SYSWM_WINDOWS)
        {
            const UINT Dpi = GetDpiForWindow(WmInfo.info.win.window);
            if (Dpi > 0)
            {
                return std::clamp(static_cast<float>(Dpi) / 96.0f, 1.0f, 3.0f);
            }
        }
    }
#endif
    return 1.0f;
}

void UEngine::ApplyWindowIcon(SDL_Window* InWindow)
{
    SDL_SysWMinfo WmInfo{};
    SDL_VERSION(&WmInfo.version);
    if (SDL_GetWindowWMInfo(InWindow, &WmInfo) && WmInfo.subsystem == SDL_SYSWM_WINDOWS)
    {
        HWND Hwnd = WmInfo.info.win.window;
        HINSTANCE HInst = GetModuleHandleW(nullptr);
        HICON BigIcon = static_cast<HICON>(LoadImageW(HInst, MAKEINTRESOURCEW(101), IMAGE_ICON, 256, 256, LR_DEFAULTCOLOR));
        HICON SmallIcon = static_cast<HICON>(LoadImageW(HInst, MAKEINTRESOURCEW(101), IMAGE_ICON, 32, 32, LR_DEFAULTCOLOR));
        if (BigIcon)   SendMessageW(Hwnd, WM_SETICON, ICON_BIG,   reinterpret_cast<LPARAM>(BigIcon));
        if (SmallIcon) SendMessageW(Hwnd, WM_SETICON, ICON_SMALL, reinterpret_cast<LPARAM>(SmallIcon));
    }
}

EPixelFormat UEngine::GetPipelineOutputFormat() const
{
    return VulkanRHI.GetViewport()->GetCurrentBackBuffer()->GetDesc().Format;
}

void UEngine::ResetAllTransientPools()
{
    for (uint32 i = 0; i < GMaxFramesInFlight; ++i)
    {
        TransientPools[i].ResetAll();
    }
}

uint64 UEngine::GetTransientPoolPeakBytes() const
{
    uint64 Total = 0;
    for (uint32 i = 0; i < GMaxFramesInFlight; ++i)
    {
        Total += TransientPools[i].GetTransientPeakBytes();
    }
    return Total;
}

bool UEngine::HandleEvent(const SDL_Event& Ev)
{
    if (Ev.type == SDL_QUIT || (Ev.type == SDL_KEYDOWN && Ev.key.keysym.sym == SDLK_ESCAPE))
    {
        bRunning = false;
        return true;
    }
    if (Ev.type == SDL_WINDOWEVENT && Ev.window.event == SDL_WINDOWEVENT_SIZE_CHANGED)
    {
        int DrawW = 0;
        int DrawH = 0;
        SDL_Vulkan_GetDrawableSize(Window, &DrawW, &DrawH);
        if (DrawW > 0 && DrawH > 0)
        {
            const FIntPoint CurSize = VulkanRHI.GetViewport()->GetSize();
            if (DrawW != CurSize.X || DrawH != CurSize.Y)
            {
                FRenderThread::Get().Flush();
                ResetAllTransientPools();
                VulkanRHI.GetViewport()->Resize(static_cast<uint32>(DrawW), static_cast<uint32>(DrawH));
            }
        }
        return true;
    }
    return false;
}

void UEngine::UpdateCameraInput(UWorld& World, float DeltaSec, bool bAllowWASD)
{
    if (!bAllowWASD)
    {
        return;
    }
    const uint8* Keys = SDL_GetKeyboardState(nullptr);
    const float Sprint = (Keys[SDL_SCANCODE_LSHIFT] || Keys[SDL_SCANCODE_RSHIFT]) ? 3.0f : 1.0f;
    const float MoveSpeed = World.Camera.MoveSpeed * Sprint * DeltaSec;
    const float YawRad = DegreesToRadians(World.Camera.YawDeg);
    const float PitchRad = DegreesToRadians(World.Camera.PitchDeg);
    const FVector Fwd(
        std::cos(PitchRad) * std::cos(YawRad),
        std::cos(PitchRad) * std::sin(YawRad),
        std::sin(PitchRad));
    const FVector Right = FVector::CrossProduct(FVector::UpVector(), Fwd).GetSafeNormal();
    if (Keys[SDL_SCANCODE_W]) World.Camera.Position = World.Camera.Position + Fwd * MoveSpeed;
    if (Keys[SDL_SCANCODE_S]) World.Camera.Position = World.Camera.Position - Fwd * MoveSpeed;
    if (Keys[SDL_SCANCODE_D]) World.Camera.Position = World.Camera.Position + Right * MoveSpeed;
    if (Keys[SDL_SCANCODE_A]) World.Camera.Position = World.Camera.Position - Right * MoveSpeed;
    if (Keys[SDL_SCANCODE_E]) World.Camera.Position = World.Camera.Position + FVector::UpVector() * MoveSpeed;
    if (Keys[SDL_SCANCODE_Q]) World.Camera.Position = World.Camera.Position - FVector::UpVector() * MoveSpeed;
}

int32 UEngine::Run(const FEngineInitParams& Params)
{
    InitParams = Params;
    SetCurrentThreadName("GameThread");
    GTIdHash = static_cast<uint32>(std::hash<std::thread::id>{}(std::this_thread::get_id()));

    FLocalizationManager::Get().LoadDefaultEngineLanguages();
    FTaskGraph::Get().Initialize();

#ifdef _WIN32
#ifdef DPI_AWARENESS_CONTEXT_PER_MONITOR_AWARE_V2
    SetProcessDpiAwarenessContext(DPI_AWARENESS_CONTEXT_PER_MONITOR_AWARE_V2);
#else
    SetProcessDPIAware();
#endif
#endif

    if (SDL_Init(SDL_INIT_VIDEO) != 0)
    {
        UNICORN_LOG(LogTemp, Error, "SDL_Init 失败: %s", SDL_GetError());
        FTaskGraph::Get().Shutdown();
        return 1;
    }

    Uint32 WindowFlags = SDL_WINDOW_VULKAN | SDL_WINDOW_RESIZABLE | SDL_WINDOW_ALLOW_HIGHDPI;
    int WinW = static_cast<int>(InitParams.InitialW);
    int WinH = static_cast<int>(InitParams.InitialH);
    if (InitParams.SmokeFrames > 0)
    {
        WindowFlags |= SDL_WINDOW_HIDDEN;
    }
    else
    {
        SDL_Rect Usable{};
        if (SDL_GetDisplayUsableBounds(0, &Usable) == 0 && Usable.w > 0 && Usable.h > 0)
        {
            WinW = std::min(WinW, std::max(640, Usable.w - 32));
            WinH = std::min(WinH, std::max(480, Usable.h - 64));
        }
        if (InitParams.bStartMaximized)
        {
            WindowFlags |= SDL_WINDOW_MAXIMIZED;
        }
    }

    Window = SDL_CreateWindow(
        InitParams.WindowTitle.c_str(),
        SDL_WINDOWPOS_CENTERED, SDL_WINDOWPOS_CENTERED,
        WinW, WinH,
        WindowFlags);
    if (!Window)
    {
        UNICORN_LOG(LogTemp, Error, "SDL_CreateWindow 失败: %s", SDL_GetError());
        SDL_Quit();
        FTaskGraph::Get().Shutdown();
        return 1;
    }
    ApplyWindowIcon(Window);

    int DrawW = 0;
    int DrawH = 0;
    SDL_Vulkan_GetDrawableSize(Window, &DrawW, &DrawH);
    if (DrawW <= 0 || DrawH <= 0)
    {
        DrawW = WinW;
        DrawH = WinH;
    }
    UNICORN_LOG(LogTemp, Display, "窗口创建完成: DPI 缩放=%.2fx | 物理绘图尺寸=%dx%d",
        GetWindowDpiScale(), DrawW, DrawH);

    if (!VulkanRHI.Initialize(Window, static_cast<uint32>(DrawW), static_cast<uint32>(DrawH), /*bEnableRHIThread=*/true))
    {
        UNICORN_LOG(LogTemp, Error, "VulkanRHI 初始化失败");
        SDL_DestroyWindow(Window);
        SDL_Quit();
        FTaskGraph::Get().Shutdown();
        return 2;
    }

    FShaderCompilerManager::Get().InitializeDefaultMappings();

    ActiveWorld = std::make_shared<UWorld>();
    bool bWorldLoaded = false;
    if (!InitParams.ScenePath.empty())
    {
        bWorldLoaded = ActiveWorld->LoadSceneFromFile(InitParams.ScenePath, VulkanRHI);
    }
    else if (!InitParams.ModelPath.empty())
    {
        bWorldLoaded = ActiveWorld->LoadStaticMeshScene(InitParams.ModelPath, InitParams.InstanceCount, InitParams.LightCount, VulkanRHI);
    }
    else
    {
        const FString DefaultScene = FPaths::ScenesDir() + "/Sponza/Sponza.uscene";
        const FString SubmoduleGltf = FPaths::ScenesDir() + "/Sponza/Assets/Sponza.gltf";
        const FString LegacySponza = FPaths::ContentDir() + "/Samples/Sponza/Sponza.gltf";
        if (std::filesystem::exists(DefaultScene))
        {
            bWorldLoaded = ActiveWorld->LoadSceneFromFile(DefaultScene, VulkanRHI);
        }
        else if (std::filesystem::exists(SubmoduleGltf))
        {
            bWorldLoaded = ActiveWorld->LoadStaticMeshScene(SubmoduleGltf, InitParams.InstanceCount, InitParams.LightCount, VulkanRHI);
        }
        else if (std::filesystem::exists(LegacySponza))
        {
            bWorldLoaded = ActiveWorld->LoadStaticMeshScene(LegacySponza, InitParams.InstanceCount, InitParams.LightCount, VulkanRHI);
        }
        else
        {
            bWorldLoaded = ActiveWorld->LoadStaticMeshScene(
                FPaths::ContentDir() + "/Samples/SampleScene.obj", InitParams.InstanceCount, InitParams.LightCount, VulkanRHI);
        }
    }

    if (!bWorldLoaded)
    {
        ActiveWorld.reset();
        VulkanRHI.Shutdown();
        SDL_DestroyWindow(Window);
        SDL_Quit();
        FTaskGraph::Get().Shutdown();
        return 3;
    }

    if (!InitParams.ExportScenePath.empty())
    {
        ActiveWorld->SaveSceneToFile(InitParams.ExportScenePath);
    }

    GPUScene.UploadFromScene(VulkanRHI, ActiveWorld->Scene);

    if (!Pipeline.Initialize(VulkanRHI, GetPipelineOutputFormat()))
    {
        GPUScene.Shutdown();
        ActiveWorld->ClearGPUResources();
        ActiveWorld.reset();
        VulkanRHI.Shutdown();
        SDL_DestroyWindow(Window);
        SDL_Quit();
        FTaskGraph::Get().Shutdown();
        return 4;
    }

    if (!InitParams.VisibilityOverride.empty())
    {
        Pipeline.GetGraphAsset().SetStageImpl("Visibility",
            InitParams.VisibilityOverride == "forward" ? "ForwardVisibilityPass" : "GPUDrivenVisibilityPass");
    }
    if (!InitParams.LightingOverride.empty())
    {
        Pipeline.GetGraphAsset().SetStageImpl("DeferredLighting",
            InitParams.LightingOverride == "standard" ? "StandardDeferredLightingPass" : "ClusteredDeferredLightingPass");
    }
    if (!InitParams.GIOverride.empty())
    {
        if (InitParams.GIOverride == "off")
            Pipeline.GetGraphAsset().SetStageImpl("GlobalIllumination", "NullRenderPass");
        else if (InitParams.GIOverride == "ssgi")
            Pipeline.GetGraphAsset().SetStageImpl("GlobalIllumination", "SSGIPass");
        else if (InitParams.GIOverride == "ddgi")
            Pipeline.GetGraphAsset().SetStageImpl("GlobalIllumination", "DDGIPass");
        else if (InitParams.GIOverride == "restir")
            Pipeline.GetGraphAsset().SetStageImpl("GlobalIllumination", "ReSTIRGIPass");
        else
            Pipeline.GetGraphAsset().SetStageImpl("GlobalIllumination", "HybridGIPass");
    }
    if (!InitParams.DenoiserOverride.empty())
    {
        if (InitParams.DenoiserOverride == "off")
            Pipeline.GetGraphAsset().SetStageImpl("GIDenoiser", "NullRenderPass");
        else if (InitParams.DenoiserOverride == "relax")
            Pipeline.GetGraphAsset().SetStageImpl("GIDenoiser", "ReLAXDenoiserPass");
        else if (InitParams.DenoiserOverride == "bilateral")
            Pipeline.GetGraphAsset().SetStageImpl("GIDenoiser", "BilateralDenoiserPass");
        else
            Pipeline.GetGraphAsset().SetStageImpl("GIDenoiser", "SVGFDenoiserPass");
    }

    if (InitParams.PointShadowCount > 0)
    {
        uint32 EnabledCount = 0;
        for (const auto& N : ActiveWorld->Nodes)
        {
            if (N && N->Type == ESceneNodeType::PointLight && EnabledCount < InitParams.PointShadowCount)
            {
                N->bCastShadow = true;
                ++EnabledCount;
            }
        }
        ActiveWorld->UpdateSceneGraphAndSyncScene(0.0f);
    }

    if (InitParams.bPlaySequence)
    {
        ActiveWorld->AnimationSequence.bPlaying = true;
    }

    if (!OnPostInitialize())
    {
        OnPreShutdown();
        Pipeline.Shutdown();
        GPUScene.Shutdown();
        if (ActiveWorld) ActiveWorld->ClearGPUResources();
        ActiveWorld.reset();
        VulkanRHI.Shutdown();
        SDL_DestroyWindow(Window);
        SDL_Quit();
        FTaskGraph::Get().Shutdown();
        return 4;
    }

    FRenderThread::Get().Start();

    bRunning = true;
    uint64 FrameIndex = 0;
    const auto StartTime = std::chrono::steady_clock::now();
    auto LastFrameTime = StartTime;

    while (bRunning)
    {
        SDL_Event Ev;
        while (SDL_PollEvent(&Ev))
        {
            HandleEvent(Ev);
        }
        if (!bRunning) break;

        if ((SDL_GetWindowFlags(Window) & SDL_WINDOW_MINIMIZED) != 0)
        {
            std::this_thread::sleep_for(std::chrono::milliseconds(10));
            continue;
        }

        const auto Now = std::chrono::steady_clock::now();
        const float TimeSec = std::chrono::duration<float>(Now - StartTime).count();
        const float DeltaSec = std::min(0.1f, std::chrono::duration<float>(Now - LastFrameTime).count());
        LastFrameTime = Now;

        TickAndRenderFrame(DeltaSec, TimeSec, FrameIndex++);

        if (InitParams.SmokeFrames > 0 && FrameIndex >= InitParams.SmokeFrames)
        {
            bRunning = false;
        }
    }

    const auto ShutdownStart = std::chrono::steady_clock::now();
    FRenderThread::Get().Stop();
    VulkanRHI.FlushRHIThread();
    VulkanRHI.WaitIdle();
    const float ShutdownMs = std::chrono::duration<float, std::milli>(std::chrono::steady_clock::now() - ShutdownStart).count();

    const uint32 RTIdHash = FRenderThread::Get().GetThreadIdHash();
    const uint32 RHIIdHash = VulkanRHI.GetRHIThreadIdHash();
    const uint64 ValErrors = VulkanRHI.GetValidationErrorCount();

    UNICORN_LOG(LogTemp, Display,
        "管线汇总 | Visibility=%s Lighting=%s GI=%s | GT=%u RT=%u RHI=%u | 独立三线程=%s | 帧=%llu | 唯一模型=%u 唯一Meshlet=%u 场景实例=%u 簇实例=%u 光源=%u | 活跃Pass=%u 裁剪=%u | 瞬态显存峰值=%.2f MB | 退出=%.2f ms | ValidationErrors=%llu",
        Pipeline.GetGraphAsset().GetStageImpl("Visibility").c_str(),
        Pipeline.GetGraphAsset().GetStageImpl("DeferredLighting").c_str(),
        Pipeline.GetGraphAsset().GetStageImpl("GlobalIllumination").c_str(),
        GTIdHash, RTIdHash, RHIIdHash,
        (GTIdHash != RTIdHash && RTIdHash != RHIIdHash && GTIdHash != RHIIdHash) ? "YES" : "NO",
        static_cast<unsigned long long>(VulkanRHI.GetCompletedFramesCount()),
        GPUScene.GetUniqueModelCount(),
        GPUScene.GetUniqueMeshletCount(),
        GPUScene.GetInstanceCount(),
        GPUScene.GetTotalMeshletInstances(),
        InitParams.LightCount,
        LastExecutedPasses, LastCulledPasses,
        static_cast<double>(GetTransientPoolPeakBytes()) / (1024.0 * 1024.0),
        ShutdownMs,
        static_cast<unsigned long long>(ValErrors));

    OnPreShutdown();
    ResetAllTransientPools();
    Pipeline.Shutdown();
    GPUScene.Shutdown();
    if (ActiveWorld) ActiveWorld->ClearGPUResources();
    ActiveWorld.reset();

    VulkanRHI.Shutdown();
    FTaskGraph::Get().Shutdown();
    SDL_DestroyWindow(Window);
    SDL_Quit();

    return (ValErrors == 0) ? 0 : 5;
}

bool UGameEngine::HandleEvent(const SDL_Event& Ev)
{
    if (UEngine::HandleEvent(Ev)) return true;

    if (Ev.type == SDL_KEYDOWN)
    {
        if (Ev.key.keysym.sym == SDLK_1)
        {
            Pipeline.GetGraphAsset().SetStageImpl("Visibility", "ForwardVisibilityPass");
            Pipeline.GetGraphAsset().SetStageImpl("DeferredLighting", "StandardDeferredLightingPass");
            UNICORN_LOG(LogTemp, Display, "已切换管线组合 1 -> Forward + Standard");
        }
        else if (Ev.key.keysym.sym == SDLK_2)
        {
            Pipeline.GetGraphAsset().SetStageImpl("Visibility", "ForwardVisibilityPass");
            Pipeline.GetGraphAsset().SetStageImpl("DeferredLighting", "ClusteredDeferredLightingPass");
            UNICORN_LOG(LogTemp, Display, "已切换管线组合 2 -> Forward + Clustered (16x9x24)");
        }
        else if (Ev.key.keysym.sym == SDLK_3)
        {
            Pipeline.GetGraphAsset().SetStageImpl("Visibility", "GPUDrivenVisibilityPass");
            Pipeline.GetGraphAsset().SetStageImpl("DeferredLighting", "StandardDeferredLightingPass");
            UNICORN_LOG(LogTemp, Display, "已切换管线组合 3 -> GPU-Driven + Standard");
        }
        else if (Ev.key.keysym.sym == SDLK_4)
        {
            Pipeline.GetGraphAsset().SetStageImpl("Visibility", "GPUDrivenVisibilityPass");
            Pipeline.GetGraphAsset().SetStageImpl("DeferredLighting", "ClusteredDeferredLightingPass");
            UNICORN_LOG(LogTemp, Display, "已切换管线组合 4 -> GPU-Driven + Clustered (默认)");
        }
        else if (Ev.key.keysym.sym == SDLK_5)
        {
            Pipeline.GetGraphAsset().SetStageImpl("GlobalIllumination", "NullRenderPass");
            UNICORN_LOG(LogTemp, Display, "已切换全局光照 -> 关闭 (Off)");
        }
        else if (Ev.key.keysym.sym == SDLK_6)
        {
            Pipeline.GetGraphAsset().SetStageImpl("GlobalIllumination", "SSGIPass");
            UNICORN_LOG(LogTemp, Display, "已切换全局光照 -> SSGI+SVGF");
        }
        else if (Ev.key.keysym.sym == SDLK_7)
        {
            Pipeline.GetGraphAsset().SetStageImpl("GlobalIllumination", "DDGIPass");
            UNICORN_LOG(LogTemp, Display, "已切换全局光照 -> DDGI Probe Volume");
        }
        else if (Ev.key.keysym.sym == SDLK_8)
        {
            Pipeline.GetGraphAsset().SetStageImpl("GlobalIllumination", "HybridGIPass");
            UNICORN_LOG(LogTemp, Display, "已切换全局光照 -> Hybrid (SSGI+DDGI 默认)");
        }
        else if (Ev.key.keysym.sym == SDLK_9)
        {
            Pipeline.GetGraphAsset().SetStageImpl("GlobalIllumination", "ReSTIRGIPass");
            UNICORN_LOG(LogTemp, Display, "已切换全局光照 -> Screen-Space ReSTIR GI");
        }
        else if (Ev.key.keysym.sym == SDLK_l && ActiveWorld)
        {
            ActiveWorld->bEnablePointLights = !ActiveWorld->bEnablePointLights;
            UNICORN_LOG(LogTemp, Display, "动态点光源已%s", ActiveWorld->bEnablePointLights ? "开启" : "关闭");
        }
    }
    else if (Ev.type == SDL_MOUSEBUTTONDOWN && Ev.button.button == SDL_BUTTON_RIGHT)
    {
        bLookingWithMouse = true;
        SDL_SetRelativeMouseMode(SDL_TRUE);
    }
    else if (Ev.type == SDL_MOUSEBUTTONUP && Ev.button.button == SDL_BUTTON_RIGHT)
    {
        bLookingWithMouse = false;
        SDL_SetRelativeMouseMode(SDL_FALSE);
    }
    else if (Ev.type == SDL_MOUSEMOTION && bLookingWithMouse && ActiveWorld)
    {
        constexpr float Sensitivity = 0.14f;
        ActiveWorld->Camera.YawDeg += static_cast<float>(Ev.motion.xrel) * Sensitivity;
        ActiveWorld->Camera.PitchDeg = std::clamp(ActiveWorld->Camera.PitchDeg - static_cast<float>(Ev.motion.yrel) * Sensitivity, -85.0f, 85.0f);
        ActiveWorld->SyncCameraToNode();
    }
    else if (Ev.type == SDL_MOUSEWHEEL && ActiveWorld)
    {
        const float WheelDelta = (Ev.wheel.direction == SDL_MOUSEWHEEL_FLIPPED)
            ? -static_cast<float>(Ev.wheel.y)
            : static_cast<float>(Ev.wheel.y);
        ActiveWorld->Camera.AdjustMoveSpeedByWheel(WheelDelta);
    }
    return false;
}

void UGameEngine::TickAndRenderFrame(float DeltaSec, float TimeSec, uint64 FrameIndex)
{
    if (!ActiveWorld) return;
    if (InitParams.bCameraSweep)
    {
        ActiveWorld->Camera.Position.X = ActiveWorld->DefaultCamera.Position.X + std::sin(TimeSec * 1.6f) * 140.0f;
        ActiveWorld->Camera.Position.Y = ActiveWorld->DefaultCamera.Position.Y + std::sin(TimeSec * 0.9f) * 260.0f;
        ActiveWorld->Camera.YawDeg = ActiveWorld->DefaultCamera.YawDeg + std::sin(TimeSec * 1.3f) * 28.0f;
        ActiveWorld->Camera.PitchDeg = ActiveWorld->DefaultCamera.PitchDeg + std::sin(TimeSec * 1.1f) * 10.0f;
    }
    UpdateCameraInput(*ActiveWorld, DeltaSec, true);
    ActiveWorld->SyncCameraToNode();
    ActiveWorld->Tick(DeltaSec, TimeSec);

    const FIntPoint VPSize = VulkanRHI.GetViewport()->GetSize();
    const FSceneView View = ActiveWorld->BuildSceneView(VPSize, TimeSec);
    const TArray<FPointLightData> FramePointLights = ActiveWorld->bEnablePointLights ? ActiveWorld->Scene.PointLights : TArray<FPointLightData>{};
    const FDirectionalLightData FrameDirLight = ActiveWorld->Scene.DirectionalLight;
    const FSkyAtmosphereData FrameSky = ActiveWorld->Scene.SkyAtmosphere;
    const TArray<FParticleEmitterData> FrameEmitters = ActiveWorld->Scene.ParticleEmitters;
    const TArray<FBillboardData> FrameBillboards = ActiveWorld->Scene.Billboards;
    const TArray<FDecalData> FrameDecals = ActiveWorld->Scene.Decals;
    const TArray<FTranslucentObjectData> FrameTranslucent = ActiveWorld->Scene.TranslucentObjects;
    const TArray<FSkeletalMeshData> FrameSkeletal = ActiveWorld->Scene.SkeletalMeshes;
    const TArray<FVegetationClusterData> FrameVegetation = ActiveWorld->Scene.VegetationClusters;
    const TArray<TSharedPtr<FPrimitiveSceneProxy>> FramePrimitives = ActiveWorld->Scene.Primitives;
    const FBox FrameSceneBounds = ActiveWorld->SceneBounds;

    ENQUEUE_RENDER_COMMAND(RenderGameFrame)(
        [this, FramePrimitives, FramePointLights, FrameDirLight, FrameSky, FrameEmitters, FrameBillboards, FrameDecals, FrameTranslucent, FrameSkeletal, FrameVegetation, FrameSceneBounds, View, FrameIndex](FRHICommandListImmediate& RHICmdList)
    {
        FScene RTScene;
        RTScene.Primitives = FramePrimitives;
        RTScene.DirectionalLight = FrameDirLight;
        RTScene.PointLights = FramePointLights;
        RTScene.SkyAtmosphere = FrameSky;
        RTScene.ParticleEmitters = FrameEmitters;
        RTScene.Billboards = FrameBillboards;
        RTScene.Decals = FrameDecals;
        RTScene.TranslucentObjects = FrameTranslucent;
        RTScene.SkeletalMeshes = FrameSkeletal;
        RTScene.VegetationClusters = FrameVegetation;
        RTScene.SceneBounds = FrameSceneBounds;

        auto BackBuffer = VulkanRHI.GetViewport()->GetCurrentBackBuffer();
        FRDGBuilder Builder(&TransientPools[FrameIndex % GMaxFramesInFlight], /*bEnableTimestamps=*/true);
        FRDGTextureHandle BackBufferHandle = Builder.RegisterExternalTexture("BackBuffer", BackBuffer, ERHIAccess::Unknown);
        Builder.QueueTextureExtraction(BackBufferHandle, ERHIAccess::Present);

        Pipeline.BuildFrame(Builder, RTScene, GPUScene, View, BackBufferHandle, EPinInspectMode::RawPassthrough, "", FrameIndex);

        Builder.Compile();
        RHICmdList.BeginFrame(FrameIndex);
        Builder.Execute(RHICmdList);
        LastCulledPasses = Builder.GetCulledPassCount();
        LastExecutedPasses = Builder.GetExecutedPassCount();

        VulkanRHI.SubmitCommandPacket(RHICmdList.ExtractPacket(), /*bPresent=*/true);
    });

    FrameEndSync.Sync();
}
