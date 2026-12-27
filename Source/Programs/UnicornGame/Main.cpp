#include "CoreMinimal.h"
#include "Logging/LogMacros.h"
#include "Math/UnicornMath.h"
#include "HAL/TaskGraph.h"
#include "Localization/LocalizationManager.h"
#include "Misc/Paths.h"
#include "VulkanDynamicRHI.h"
#include "RenderingThread.h"
#include "ShaderCompiler.h"
#include "RDGBuilder.h"
#include "RenderPass.h"
#include "AssetImporter.h"
#include "AssetArchive.h"
#include "Scene.h"
#include "ForwardVisibilityPass.h"
#include "StandardDeferredLightingPass.h"
#include "ToneMappingPass.h"

#include <SDL.h>
#include <SDL_syswm.h>
#include <windows.h>

namespace
{
    uint32 ParseSmokeFrames(int Argc, char** Argv)
    {
        for (int i = 1; i + 1 < Argc; ++i)
        {
            if (std::strcmp(Argv[i], "--smoke-frames") == 0)
            {
                return static_cast<uint32>(std::max(1, std::atoi(Argv[i + 1])));
            }
        }
        return 0;
    }

    FString ParseModelPath(int Argc, char** Argv)
    {
        for (int i = 1; i + 1 < Argc; ++i)
        {
            if (std::strcmp(Argv[i], "--model") == 0)
            {
                return Argv[i + 1];
            }
        }
        return FString(UNICORN_SOURCE_DIR) + "/Content/Samples/SampleScene.obj";
    }

    void ApplyWindowIcon(SDL_Window* Window)
    {
        SDL_SysWMinfo WmInfo{};
        SDL_VERSION(&WmInfo.version);
        if (SDL_GetWindowWMInfo(Window, &WmInfo) && WmInfo.subsystem == SDL_SYSWM_WINDOWS)
        {
            HWND Hwnd = WmInfo.info.win.window;
            HINSTANCE HInst = GetModuleHandleW(nullptr);
            HICON BigIcon = static_cast<HICON>(LoadImageW(HInst, MAKEINTRESOURCEW(101), IMAGE_ICON, 256, 256, LR_DEFAULTCOLOR));
            HICON SmallIcon = static_cast<HICON>(LoadImageW(HInst, MAKEINTRESOURCEW(101), IMAGE_ICON, 32, 32, LR_DEFAULTCOLOR));
            if (BigIcon)   SendMessageW(Hwnd, WM_SETICON, ICON_BIG,   reinterpret_cast<LPARAM>(BigIcon));
            if (SmallIcon) SendMessageW(Hwnd, WM_SETICON, ICON_SMALL, reinterpret_cast<LPARAM>(SmallIcon));
        }
    }
}

int main(int Argc, char** Argv)
{
    SetCurrentThreadName("GameThread");
    const uint32 GTIdHash = static_cast<uint32>(std::hash<std::thread::id>{}(std::this_thread::get_id()));
    const uint32 SmokeFrames = ParseSmokeFrames(Argc, Argv);
    const FString ModelPath = ParseModelPath(Argc, Argv);

    UNICORN_LOG(LogTemp, Display, "UnicornEngine Game Mode 启动 (M2 延迟渲染管线, SmokeFrames=%u)", SmokeFrames);

    // 1. Core services
    FLocalizationManager::Get().LoadDefaultEngineLanguages();
    FTaskGraph::Get().Initialize();

    // 2. SDL2 Window
    if (SDL_Init(SDL_INIT_VIDEO) != 0)
    {
        UNICORN_LOG(LogTemp, Error, "SDL_Init 失败: %s", SDL_GetError());
        return 1;
    }

    constexpr uint32 InitialW = 1280;
    constexpr uint32 InitialH = 720;
    Uint32 WindowFlags = SDL_WINDOW_VULKAN | SDL_WINDOW_RESIZABLE;
    if (SmokeFrames > 0)
    {
        WindowFlags |= SDL_WINDOW_HIDDEN;
    }

    SDL_Window* Window = SDL_CreateWindow(
        "UnicornEngine Game (M2 Deferred)",
        SDL_WINDOWPOS_CENTERED, SDL_WINDOWPOS_CENTERED,
        static_cast<int>(InitialW), static_cast<int>(InitialH),
        WindowFlags);
    if (!Window)
    {
        UNICORN_LOG(LogTemp, Error, "SDL_CreateWindow 失败: %s", SDL_GetError());
        SDL_Quit();
        return 1;
    }
    ApplyWindowIcon(Window);

    // 3. Vulkan 1.3 RHI + RHIThread
    FVulkanDynamicRHI VulkanRHI;
    if (!VulkanRHI.Initialize(Window, InitialW, InitialH, /*bEnableRHIThread=*/true))
    {
        UNICORN_LOG(LogTemp, Error, "VulkanRHI 初始化失败");
        SDL_DestroyWindow(Window);
        SDL_Quit();
        return 2;
    }

    // 4. Shader virtual path mounts
    FShaderCompilerManager::Get().InitializeDefaultMappings();

    // 5. Load scene model (via .uasset cache when available, otherwise Assimp + meshoptimizer cook)
    const FString MeshStem = std::filesystem::path(ModelPath).stem().string();
    const FString CookedPath = FPaths::AssetCacheDir() + "/" + MeshStem + ".uasset";

    TSharedPtr<UStaticMesh> SceneMesh = FAssetArchive::LoadStaticMesh(CookedPath);
    if (!SceneMesh)
    {
        FAssimpImporter Importer;
        FAssetImportOptions Opts;
        Opts.bConvertToUECoords = true;
        Opts.UniformScale = 100.0f;
        SceneMesh = Importer.ImportStaticMesh(ModelPath, Opts);
        if (SceneMesh)
        {
            FAssetArchive::SaveStaticMesh(*SceneMesh, CookedPath);
        }
    }
    if (!SceneMesh || !SceneMesh->IsValid())
    {
        UNICORN_LOG(LogTemp, Error, "加载场景模型失败: %s", ModelPath.c_str());
        VulkanRHI.Shutdown();
        SDL_DestroyWindow(Window);
        SDL_Quit();
        return 3;
    }
    SceneMesh->UploadToGPU(VulkanRHI);

    // 6. Initialize Render Passes & Register Stage Slots
    FForwardVisibilityPass ForwardVisPass;
    FStandardDeferredLightingPass StdDeferredPass;
    FToneMappingPass ToneMapPass;

    const EPixelFormat SwapFmt = VulkanRHI.GetViewport()->GetCurrentBackBuffer()->GetDesc().Format;
    if (!ForwardVisPass.Initialize(VulkanRHI) ||
        !StdDeferredPass.Initialize(VulkanRHI) ||
        !ToneMapPass.Initialize(VulkanRHI, SwapFmt))
    {
        UNICORN_LOG(LogTemp, Error, "延迟渲染管线 Pass 初始化失败");
        ToneMapPass.Shutdown();
        StdDeferredPass.Shutdown();
        ForwardVisPass.Shutdown();
        SceneMesh.reset();
        VulkanRHI.Shutdown();
        SDL_DestroyWindow(Window);
        SDL_Quit();
        return 4;
    }

    auto& StageReg = FRenderStageRegistry::Get();
    StageReg.RegisterPassImplementation("Visibility", "ForwardVisibilityPass");
    StageReg.RegisterPassImplementation("DeferredLighting", "StandardDeferredLightingPass");
    StageReg.RegisterPassImplementation("PostProcess", "ToneMappingPass");

    // 7. Build Scene (1 directional light + 4 orbiting colored dynamic point lights)
    FScene RenderScene;
    auto Proxy = std::make_shared<FPrimitiveSceneProxy>();
    Proxy->Name = SceneMesh->Name;
    Proxy->Mesh = SceneMesh;
    RenderScene.Primitives.push_back(Proxy);

    RenderScene.DirectionalLight.Direction = FVector(0.45f, 0.35f, -0.82f).GetSafeNormal();
    RenderScene.DirectionalLight.Color = FVector(1.0f, 0.96f, 0.88f);
    RenderScene.DirectionalLight.Intensity = 2.6f;

    RenderScene.PointLights.resize(4);
    RenderScene.PointLights[0] = { FVector(180, 120, 160), 650.0f, FVector(1.0f, 0.45f, 0.25f), 14.0f };
    RenderScene.PointLights[1] = { FVector(-180, 120, 160), 650.0f, FVector(0.25f, 0.72f, 1.0f), 14.0f };
    RenderScene.PointLights[2] = { FVector(180, -120, 160), 650.0f, FVector(0.35f, 1.0f, 0.55f), 12.0f };
    RenderScene.PointLights[3] = { FVector(-180, -120, 160), 650.0f, FVector(0.85f, 0.42f, 1.0f), 12.0f };

    // Auto-frame camera based on mesh bounds in UE LH Z-Up (cm)
    const FBox& Bounds = SceneMesh->RenderData.LocalBounds;
    const FVector Center = (Bounds.Min + Bounds.Max) * 0.5f;
    const float Radius = std::max(120.0f, (Bounds.Max - Bounds.Min).Size() * 0.5f);
    FVector CamPos = Center + FVector(-Radius * 1.15f, -Radius * 0.65f, Radius * 0.62f);
    float CamYaw = 28.0f;
    float CamPitch = -22.0f;

    // 8. Start Render Thread & RDG Transient Pool
    FRenderThread::Get().Start();
    FFrameEndSync FrameEndSync;
    FRDGTexturePool TransientPool;

    bool bRunning = true;
    uint64 FrameIndex = 0;
    uint32 LastCulled = 0;
    uint32 LastExecuted = 0;
    const auto StartTime = std::chrono::steady_clock::now();
    auto LastFrameTime = StartTime;

    while (bRunning)
    {
        SDL_Event Ev;
        while (SDL_PollEvent(&Ev))
        {
            if (Ev.type == SDL_QUIT || (Ev.type == SDL_KEYDOWN && Ev.key.keysym.sym == SDLK_ESCAPE))
            {
                bRunning = false;
            }
            else if (Ev.type == SDL_WINDOWEVENT && Ev.window.event == SDL_WINDOWEVENT_SIZE_CHANGED)
            {
                const uint32 NewW = static_cast<uint32>(std::max(1, Ev.window.data1));
                const uint32 NewH = static_cast<uint32>(std::max(1, Ev.window.data2));
                FRenderThread::Get().Flush();
                TransientPool.ResetAll();
                VulkanRHI.GetViewport()->Resize(NewW, NewH);
            }
        }

        if (!bRunning)
        {
            break;
        }
        if ((SDL_GetWindowFlags(Window) & SDL_WINDOW_MINIMIZED) != 0)
        {
            std::this_thread::sleep_for(std::chrono::milliseconds(10));
            continue;
        }

        const auto Now = std::chrono::steady_clock::now();
        const float TimeSec = std::chrono::duration<float>(Now - StartTime).count();
        const float DeltaSec = std::min(0.1f, std::chrono::duration<float>(Now - LastFrameTime).count());
        LastFrameTime = Now;

        // Basic WASD free-cam movement (UE LH Z-Up)
        const uint8* Keys = SDL_GetKeyboardState(nullptr);
        const float MoveSpeed = Radius * 0.85f * DeltaSec;
        const FQuat CamRot = FRotator(CamPitch, CamYaw, 0.0f).ToQuat();
        const FMatrix RotMat = FMatrix::Rotation(CamRot);
        const FVector Fwd = RotMat.TransformVector(FVector::ForwardVector()).GetSafeNormal();
        const FVector Right = RotMat.TransformVector(FVector::RightVector()).GetSafeNormal();
        if (Keys[SDL_SCANCODE_W]) CamPos = CamPos + Fwd * MoveSpeed;
        if (Keys[SDL_SCANCODE_S]) CamPos = CamPos - Fwd * MoveSpeed;
        if (Keys[SDL_SCANCODE_D]) CamPos = CamPos + Right * MoveSpeed;
        if (Keys[SDL_SCANCODE_A]) CamPos = CamPos - Right * MoveSpeed;

        // Orbit dynamic point lights
        for (size_t i = 0; i < RenderScene.PointLights.size(); ++i)
        {
            const float Angle = TimeSec * 0.9f + static_cast<float>(i) * (UNICORN_PI * 0.5f);
            RenderScene.PointLights[i].Position = Center + FVector(
                std::cos(Angle) * Radius * 0.55f,
                std::sin(Angle) * Radius * 0.55f,
                Radius * 0.25f + std::sin(TimeSec * 2.0f + static_cast<float>(i)) * 45.0f);
        }

        const FIntPoint VPSize = VulkanRHI.GetViewport()->GetSize();
        const float Aspect = static_cast<float>(VPSize.X) / static_cast<float>(std::max(1, VPSize.Y));

        FSceneView View;
        View.ViewportSize = VPSize;
        View.CameraPosition = CamPos;
        View.ViewMatrix = FMatrix::LookAtLH(CamPos, Center, FVector::UpVector());
        View.ProjMatrix = FMatrix::PerspectiveReversedZ(DegreesToRadians(52.0f), Aspect, 10.0f);
        View.ViewProjMatrix = View.ProjMatrix * View.ViewMatrix;
        View.InvViewProjMatrix = View.ViewProjMatrix.Inverted();
        View.TimeSeconds = TimeSec;

        const uint64 ThisFrame = FrameIndex++;
        const TArray<FPointLightData> FramePointLights = RenderScene.PointLights;
        const FDirectionalLightData FrameDirLight = RenderScene.DirectionalLight;

        ENQUEUE_RENDER_COMMAND(RenderM2DeferredFrame)(
            [&VulkanRHI, &ForwardVisPass, &StdDeferredPass, &ToneMapPass, &TransientPool,
             SceneMesh, FramePointLights, FrameDirLight, View, ThisFrame, &LastCulled, &LastExecuted](FRHICommandListImmediate& RHICmdList)
        {
            FScene RTScene;
            auto RTProxy = std::make_shared<FPrimitiveSceneProxy>();
            RTProxy->Name = SceneMesh->Name;
            RTProxy->Mesh = SceneMesh;
            RTScene.Primitives.push_back(RTProxy);
            RTScene.DirectionalLight = FrameDirLight;
            RTScene.PointLights = FramePointLights;

            auto BackBuffer = VulkanRHI.GetViewport()->GetCurrentBackBuffer();

            FRDGBuilder Builder(&TransientPool, /*bEnableTimestamps=*/true);
            FRDGTextureHandle BackBufferHandle = Builder.RegisterExternalTexture("BackBuffer", BackBuffer, ERHIAccess::Unknown);
            Builder.QueueTextureExtraction(BackBufferHandle, ERHIAccess::Present);

            FGBufferTargets GBuffer = ForwardVisPass.AddToRDG(Builder, RTScene, View);
            FRDGTextureHandle SceneHDR = StdDeferredPass.AddToRDG(Builder, GBuffer, RTScene, View);
            ToneMapPass.AddToRDG(Builder, SceneHDR, BackBufferHandle, View);

            Builder.Compile();
            RHICmdList.BeginFrame(ThisFrame);
            Builder.Execute(RHICmdList);
            LastCulled = Builder.GetCulledPassCount();
            LastExecuted = Builder.GetExecutedPassCount();

            VulkanRHI.SubmitCommandPacket(RHICmdList.ExtractPacket(), /*bPresent=*/true);
        });

        FrameEndSync.Sync();

        if (SmokeFrames > 0 && FrameIndex >= SmokeFrames)
        {
            bRunning = false;
        }
    }

    // 9. Clean shutdown
    const auto ShutdownStart = std::chrono::steady_clock::now();
    FRenderThread::Get().Stop();
    VulkanRHI.FlushRHIThread();
    VulkanRHI.WaitIdle();
    const float ShutdownMs = std::chrono::duration<float, std::milli>(std::chrono::steady_clock::now() - ShutdownStart).count();

    const uint32 RTIdHash = FRenderThread::Get().GetThreadIdHash();
    const uint32 RHIIdHash = VulkanRHI.GetRHIThreadIdHash();
    const uint64 ValErrors = VulkanRHI.GetValidationErrorCount();

    UNICORN_LOG(LogTemp, Display,
        "M2 延迟管线汇总 | GT=%u RT=%u RHI=%u | 独立三线程=%s | 帧=%llu | 活跃Pass=%u 裁剪=%u | 瞬态显存峰值=%.2f MB | 退出=%.2f ms | ValidationErrors=%llu",
        GTIdHash, RTIdHash, RHIIdHash,
        (GTIdHash != RTIdHash && RTIdHash != RHIIdHash && GTIdHash != RHIIdHash) ? "YES" : "NO",
        static_cast<unsigned long long>(VulkanRHI.GetCompletedFramesCount()),
        LastExecuted, LastCulled,
        static_cast<double>(TransientPool.GetTransientPeakBytes()) / (1024.0 * 1024.0),
        ShutdownMs,
        static_cast<unsigned long long>(ValErrors));

    TransientPool.ResetAll();
    ToneMapPass.Shutdown();
    StdDeferredPass.Shutdown();
    ForwardVisPass.Shutdown();
    RenderScene.Primitives.clear();
    Proxy.reset();
    SceneMesh.reset();

    VulkanRHI.Shutdown();
    FTaskGraph::Get().Shutdown();
    SDL_DestroyWindow(Window);
    SDL_Quit();

    return (ValErrors == 0) ? 0 : 5;
}
