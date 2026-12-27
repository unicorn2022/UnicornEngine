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
#include "GPUScene.h"
#include "ForwardVisibilityPass.h"
#include "GPUDrivenVisibilityPass.h"
#include "CascadedShadowPass.h"
#include "StandardDeferredLightingPass.h"
#include "ClusteredDeferredLightingPass.h"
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
        const FString SponzaPath = FPaths::ContentDir() + "/Samples/Sponza/Sponza.gltf";
        if (std::filesystem::exists(SponzaPath))
        {
            return SponzaPath;
        }
        return FPaths::ContentDir() + "/Samples/SampleScene.obj";
    }

    bool ParseUseGPUDriven(int Argc, char** Argv)
    {
        for (int i = 1; i + 1 < Argc; ++i)
        {
            if (std::strcmp(Argv[i], "--visibility") == 0)
            {
                return std::strcmp(Argv[i + 1], "forward") != 0;
            }
        }
        return true; // Default: GPU-Driven Two-Pass Hi-Z
    }

    uint32 ParseInstanceCount(int Argc, char** Argv)
    {
        for (int i = 1; i + 1 < Argc; ++i)
        {
            if (std::strcmp(Argv[i], "--instances") == 0)
            {
                return static_cast<uint32>(std::max(1, std::atoi(Argv[i + 1])));
            }
        }
        return 1;
    }

    bool ParseUseClustered(int Argc, char** Argv)
    {
        for (int i = 1; i + 1 < Argc; ++i)
        {
            if (std::strcmp(Argv[i], "--lighting") == 0)
            {
                return std::strcmp(Argv[i + 1], "standard") != 0;
            }
        }
        return true; // Default: Clustered 16x9x24 (combo 4)
    }

    uint32 ParseLightCount(int Argc, char** Argv)
    {
        for (int i = 1; i + 1 < Argc; ++i)
        {
            if (std::strcmp(Argv[i], "--lights") == 0)
            {
                return static_cast<uint32>(std::clamp(std::atoi(Argv[i + 1]), 0, 1024));
            }
        }
        return 16;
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
    bool bUseGPUDriven = ParseUseGPUDriven(Argc, Argv);
    bool bUseClustered = ParseUseClustered(Argc, Argv);
    const uint32 RequestedInstances = ParseInstanceCount(Argc, Argv);
    const uint32 RequestedLights = ParseLightCount(Argc, Argv);

    UNICORN_LOG(LogTemp, Display,
        "UnicornEngine Game Mode 启动 (M3 2x2 管线, Visibility=%s, Lighting=%s, Instances=%u, Lights=%u, SmokeFrames=%u)",
        bUseGPUDriven ? "GPUDriven" : "Forward",
        bUseClustered ? "Clustered" : "Standard",
        RequestedInstances, RequestedLights, SmokeFrames);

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
        "UnicornEngine Game (M3 GPU-Driven Deferred)",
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

    // 5. Load per-model asset (hits cache/Assets/<Stem>_<PathHash>.uasset if source & options hash match,
    //    otherwise imports via Assimp, expands per-section Meshlet clusters, and writes cache)
    FAssetImportOptions ImportOpts;
    ImportOpts.bConvertToUECoords = true;
    ImportOpts.UniformScale = 100.0f;
    ImportOpts.bGenerateLODs = true;
    ImportOpts.bBuildMeshlets = true;

    TSharedPtr<UStaticMesh> SceneMesh = FAssetArchive::LoadOrCookStaticMesh(ModelPath, ImportOpts);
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
    FGPUDrivenVisibilityPass GPUDrivenVisPass;
    FCascadedShadowPass CascadedShadowPass;
    FStandardDeferredLightingPass StdDeferredPass;
    FClusteredDeferredLightingPass ClusteredDeferredPass;
    FToneMappingPass ToneMapPass;

    const EPixelFormat SwapFmt = VulkanRHI.GetViewport()->GetCurrentBackBuffer()->GetDesc().Format;
    if (!ForwardVisPass.Initialize(VulkanRHI) ||
        !GPUDrivenVisPass.Initialize(VulkanRHI) ||
        !CascadedShadowPass.Initialize(VulkanRHI) ||
        !StdDeferredPass.Initialize(VulkanRHI) ||
        !ClusteredDeferredPass.Initialize(VulkanRHI) ||
        !ToneMapPass.Initialize(VulkanRHI, SwapFmt))
    {
        UNICORN_LOG(LogTemp, Error, "延迟渲染管线 Pass 初始化失败");
        ToneMapPass.Shutdown();
        ClusteredDeferredPass.Shutdown();
        StdDeferredPass.Shutdown();
        CascadedShadowPass.Shutdown();
        GPUDrivenVisPass.Shutdown();
        ForwardVisPass.Shutdown();
        SceneMesh.reset();
        VulkanRHI.Shutdown();
        SDL_DestroyWindow(Window);
        SDL_Quit();
        return 4;
    }

    auto& StageReg = FRenderStageRegistry::Get();
    StageReg.RegisterPassImplementation("Visibility", "ForwardVisibilityPass");
    StageReg.RegisterPassImplementation("Visibility", "GPUDrivenVisibilityPass");
    StageReg.RegisterPassImplementation("ShadowMap", "CascadedShadowPass");
    StageReg.RegisterPassImplementation("DeferredLighting", "StandardDeferredLightingPass");
    StageReg.RegisterPassImplementation("DeferredLighting", "ClusteredDeferredLightingPass");
    StageReg.RegisterPassImplementation("PostProcess", "ToneMappingPass");

    // 7. Build Scene (1 directional light + dynamic point lights + optional instance grid)
    FScene RenderScene;
    const FBox& Bounds = SceneMesh->RenderData.LocalBounds;
    const FVector Center = (Bounds.Min + Bounds.Max) * 0.5f;
    const float ExtentX = Bounds.Max.X - Bounds.Min.X;
    const float ExtentY = Bounds.Max.Y - Bounds.Min.Y;
    const float Radius = std::max(120.0f, (Bounds.Max - Bounds.Min).Size() * 0.5f);
    const bool bIsLargeInterior = (ExtentX > 1500.0f) && (RequestedInstances == 1);
    const uint32 GridSide = static_cast<uint32>(std::ceil(std::sqrt(static_cast<double>(RequestedInstances))));
    const float GridSpacing = std::max(300.0f, ExtentX * 1.15f);

    for (uint32 i = 0; i < RequestedInstances; ++i)
    {
        auto P = std::make_shared<FPrimitiveSceneProxy>();
        P->Name = SceneMesh->Name + "_" + std::to_string(i);
        P->Mesh = SceneMesh;
        if (RequestedInstances > 1)
        {
            const uint32 GX = i % GridSide;
            const uint32 GY = i / GridSide;
            const float OffsetX = (static_cast<float>(GX) - static_cast<float>(GridSide - 1) * 0.5f) * GridSpacing;
            const float OffsetY = (static_cast<float>(GY) - static_cast<float>(GridSide - 1) * 0.5f) * GridSpacing;
            P->LocalToWorld = FMatrix::Translation(FVector(OffsetX, OffsetY, 0.0f));
            P->PrevLocalToWorld = P->LocalToWorld;
        }
        RenderScene.Primitives.push_back(P);
    }

    FGPUScene GPUScene;
    GPUScene.UploadFromScene(VulkanRHI, RenderScene);

    // Steep sun angle for Sponza atrium roof opening so crisp shafts & shadows land on arches/floor
    RenderScene.DirectionalLight.Direction = bIsLargeInterior
        ? FVector(0.28f, 0.34f, -0.90f).GetSafeNormal()
        : FVector(0.62f, 0.38f, -0.68f).GetSafeNormal();
    RenderScene.DirectionalLight.Color = FVector(1.0f, 0.96f, 0.88f);
    RenderScene.DirectionalLight.Intensity = 5.2f;

    // Procedural dynamic point lights (warm torch/amber palette for Sponza interior, rainbow for small tests)
    RenderScene.PointLights.resize(RequestedLights);
    const float LightIntensity = bIsLargeInterior
        ? std::clamp(16.0f / static_cast<float>(std::max(1u, RequestedLights)), 0.5f, 2.2f)
        : std::clamp(10.0f / static_cast<float>(std::max(1u, RequestedLights)), 0.35f, 1.6f);
    const float LightRadius = bIsLargeInterior
        ? std::max(380.0f, ExtentX * 0.24f)
        : std::max(220.0f, Radius * 0.55f);
    for (uint32 i = 0; i < RequestedLights; ++i)
    {
        const float T = static_cast<float>(i) / static_cast<float>(std::max(1u, RequestedLights));
        FVector Col(1.0f, 1.0f, 1.0f);
        if (bIsLargeInterior)
        {
            const float WarmT = 0.5f + 0.5f * std::sin(T * 2.0f * UNICORN_PI * 2.0f);
            Col = FVector(1.0f, 0.70f + 0.18f * WarmT, 0.36f + 0.32f * WarmT);
        }
        else
        {
            const float Hue = std::fmod(T * 6.0f, 6.0f);
            const float X = 1.0f - std::abs(std::fmod(Hue, 2.0f) - 1.0f);
            if (Hue < 1.0f) Col = FVector(1.0f, X, 0.2f);
            else if (Hue < 2.0f) Col = FVector(X, 1.0f, 0.2f);
            else if (Hue < 3.0f) Col = FVector(0.2f, 1.0f, X);
            else if (Hue < 4.0f) Col = FVector(0.2f, X, 1.0f);
            else if (Hue < 5.0f) Col = FVector(X, 0.2f, 1.0f);
            else Col = FVector(1.0f, 0.2f, X);
        }

        RenderScene.PointLights[i] = { Center, LightRadius, Col, LightIntensity };
    }
    bool bEnablePointLights = true;

    // Auto-frame camera in UE LH Z-Up (cm)
    FVector CamPos;
    float CamYaw = 0.0f;
    float CamPitch = 0.0f;
    if (bIsLargeInterior)
    {
        // Place inside atrium/corridor at eye height looking along +X
        CamPos = FVector(Center.X - ExtentX * 0.30f, Center.Y, Bounds.Min.Z + 185.0f);
        CamYaw = 0.0f;
        CamPitch = 6.0f;
    }
    else
    {
        const float CamDistScale = (RequestedInstances > 1) ? static_cast<float>(GridSide) * 0.85f : 1.0f;
        CamPos = Center + FVector(-Radius * 1.15f * CamDistScale, -Radius * 0.65f * CamDistScale, Radius * 0.62f * CamDistScale);
        const FVector ToCenter = (Center - CamPos).GetSafeNormal();
        CamYaw = std::atan2(ToCenter.Y, ToCenter.X) * (180.0f / UNICORN_PI);
        CamPitch = std::asin(std::clamp(ToCenter.Z, -0.99f, 0.99f)) * (180.0f / UNICORN_PI);
    }
    FMatrix PrevViewProj = FMatrix::Identity();
    bool bHasPrevViewProj = false;
    bool bLookingWithMouse = false;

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
            else if (Ev.type == SDL_KEYDOWN && Ev.key.keysym.sym == SDLK_1)
            {
                bUseGPUDriven = false; bUseClustered = false;
                UNICORN_LOG(LogTemp, Display, "已切换管线组合 1 -> Forward + Standard");
            }
            else if (Ev.type == SDL_KEYDOWN && Ev.key.keysym.sym == SDLK_2)
            {
                bUseGPUDriven = false; bUseClustered = true;
                UNICORN_LOG(LogTemp, Display, "已切换管线组合 2 -> Forward + Clustered (16x9x24)");
            }
            else if (Ev.type == SDL_KEYDOWN && Ev.key.keysym.sym == SDLK_3)
            {
                bUseGPUDriven = true; bUseClustered = false;
                UNICORN_LOG(LogTemp, Display, "已切换管线组合 3 -> GPU-Driven + Standard");
            }
            else if (Ev.type == SDL_KEYDOWN && Ev.key.keysym.sym == SDLK_4)
            {
                bUseGPUDriven = true; bUseClustered = true;
                UNICORN_LOG(LogTemp, Display, "已切换管线组合 4 -> GPU-Driven + Clustered (默认)");
            }
            else if (Ev.type == SDL_KEYDOWN && Ev.key.keysym.sym == SDLK_l)
            {
                bEnablePointLights = !bEnablePointLights;
                UNICORN_LOG(LogTemp, Display, "动态点光源已%s（便于对比纯太阳 CSM 阴影）", bEnablePointLights ? "开启" : "关闭");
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
            else if (Ev.type == SDL_MOUSEMOTION && bLookingWithMouse)
            {
                constexpr float Sensitivity = 0.14f;
                CamYaw += static_cast<float>(Ev.motion.xrel) * Sensitivity;
                CamPitch = std::clamp(CamPitch - static_cast<float>(Ev.motion.yrel) * Sensitivity, -85.0f, 85.0f);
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

        // UE-style free-fly camera (RMB look, WASD move, Q/E down/up, Shift sprint)
        const uint8* Keys = SDL_GetKeyboardState(nullptr);
        const float BaseSpeed = bIsLargeInterior ? 380.0f : (Radius * 0.85f);
        const float Sprint = (Keys[SDL_SCANCODE_LSHIFT] || Keys[SDL_SCANCODE_RSHIFT]) ? 3.0f : 1.0f;
        const float MoveSpeed = BaseSpeed * Sprint * DeltaSec;
        const float YawRad = DegreesToRadians(CamYaw);
        const float PitchRad = DegreesToRadians(CamPitch);
        const FVector Fwd(
            std::cos(PitchRad) * std::cos(YawRad),
            std::cos(PitchRad) * std::sin(YawRad),
            std::sin(PitchRad));
        const FVector Right = FVector::CrossProduct(FVector::UpVector(), Fwd).GetSafeNormal();
        if (Keys[SDL_SCANCODE_W]) CamPos = CamPos + Fwd * MoveSpeed;
        if (Keys[SDL_SCANCODE_S]) CamPos = CamPos - Fwd * MoveSpeed;
        if (Keys[SDL_SCANCODE_D]) CamPos = CamPos + Right * MoveSpeed;
        if (Keys[SDL_SCANCODE_A]) CamPos = CamPos - Right * MoveSpeed;
        if (Keys[SDL_SCANCODE_E]) CamPos = CamPos + FVector::UpVector() * MoveSpeed;
        if (Keys[SDL_SCANCODE_Q]) CamPos = CamPos - FVector::UpVector() * MoveSpeed;

        // Animate dynamic point lights
        const float SceneSpan = std::max(1.0f, static_cast<float>(GridSide));
        for (size_t i = 0; i < RenderScene.PointLights.size(); ++i)
        {
            const float Fi = static_cast<float>(i);
            if (bIsLargeInterior)
            {
                const float T = static_cast<float>(i) / static_cast<float>(std::max<size_t>(1, RenderScene.PointLights.size()));
                const float XPos = Center.X + (T - 0.5f) * ExtentX * 0.78f;
                const float YPos = Center.Y + std::sin(TimeSec * 0.8f + Fi * 1.1f) * ExtentY * 0.22f;
                const float ZPos = Bounds.Min.Z + 220.0f + ((i % 2 == 0) ? 0.0f : 320.0f) + std::sin(TimeSec * 1.5f + Fi) * 35.0f;
                RenderScene.PointLights[i].Position = FVector(XPos, YPos, ZPos);
            }
            else
            {
                const float RingT = static_cast<float>(i % 4) * 0.22f + 0.35f;
                const float OrbitR = Radius * SceneSpan * RingT * 0.72f;
                const float Speed = 0.55f + static_cast<float>(i % 3) * 0.22f;
                const float Angle = TimeSec * Speed + Fi * (2.0f * UNICORN_PI / std::max(1.0f, static_cast<float>(RenderScene.PointLights.size())));
                RenderScene.PointLights[i].Position = Center + FVector(
                    std::cos(Angle) * OrbitR,
                    std::sin(Angle) * OrbitR,
                    Radius * 0.28f + std::sin(TimeSec * 1.6f + Fi * 0.7f) * 55.0f);
            }
        }

        const FIntPoint VPSize = VulkanRHI.GetViewport()->GetSize();
        const float Aspect = static_cast<float>(VPSize.X) / static_cast<float>(std::max(1, VPSize.Y));

        FSceneView View;
        View.ViewportSize = VPSize;
        View.CameraPosition = CamPos;
        View.NearZ = 10.0f;
        View.FarZ = 12000.0f;
        View.ViewMatrix = FMatrix::LookAtLH(CamPos, CamPos + Fwd * 100.0f, FVector::UpVector());
        View.ProjMatrix = FMatrix::PerspectiveReversedZ(DegreesToRadians(52.0f), Aspect, View.NearZ);
        View.ViewProjMatrix = View.ProjMatrix * View.ViewMatrix;
        View.InvViewProjMatrix = View.ViewProjMatrix.Inverted();
        View.PrevViewProjMatrix = bHasPrevViewProj ? PrevViewProj : View.ViewProjMatrix;
        View.TimeSeconds = TimeSec;
        PrevViewProj = View.ViewProjMatrix;
        bHasPrevViewProj = true;

        const uint64 ThisFrame = FrameIndex++;
        const bool FrameUseGPUDriven = bUseGPUDriven;
        const bool FrameUseClustered = bUseClustered;
        const TArray<FPointLightData> FramePointLights = bEnablePointLights ? RenderScene.PointLights : TArray<FPointLightData>{};
        const FDirectionalLightData FrameDirLight = RenderScene.DirectionalLight;
        const TArray<TSharedPtr<FPrimitiveSceneProxy>> FramePrimitives = RenderScene.Primitives;

        ENQUEUE_RENDER_COMMAND(RenderM3DeferredFrame)(
            [&VulkanRHI, &ForwardVisPass, &GPUDrivenVisPass, &GPUScene, &CascadedShadowPass,
             &StdDeferredPass, &ClusteredDeferredPass, &ToneMapPass, &TransientPool,
             FramePrimitives, FramePointLights, FrameDirLight, FrameUseGPUDriven, FrameUseClustered,
             View, ThisFrame, &LastCulled, &LastExecuted](FRHICommandListImmediate& RHICmdList)
        {
            FScene RTScene;
            RTScene.Primitives = FramePrimitives;
            RTScene.DirectionalLight = FrameDirLight;
            RTScene.PointLights = FramePointLights;

            auto BackBuffer = VulkanRHI.GetViewport()->GetCurrentBackBuffer();

            FRDGBuilder Builder(&TransientPool, /*bEnableTimestamps=*/true);
            FRDGTextureHandle BackBufferHandle = Builder.RegisterExternalTexture("BackBuffer", BackBuffer, ERHIAccess::Unknown);
            Builder.QueueTextureExtraction(BackBufferHandle, ERHIAccess::Present);

            FGBufferTargets GBuffer = FrameUseGPUDriven
                ? GPUDrivenVisPass.AddToRDG(Builder, GPUScene, View)
                : ForwardVisPass.AddToRDG(Builder, RTScene, View);

            FCascadedShadowData ShadowData = CascadedShadowPass.AddToRDG(Builder, RTScene, View);

            FRDGTextureHandle SceneHDR = FrameUseClustered
                ? ClusteredDeferredPass.AddToRDG(Builder, GBuffer, RTScene, View, &ShadowData)
                : StdDeferredPass.AddToRDG(Builder, GBuffer, RTScene, View, &ShadowData);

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
        "M3 管线汇总 | Visibility=%s Lighting=%s | GT=%u RT=%u RHI=%u | 独立三线程=%s | 帧=%llu | 唯一模型=%u 唯一Meshlet=%u 场景实例=%u 簇实例=%u 光源=%u | 活跃Pass=%u 裁剪=%u | 瞬态显存峰值=%.2f MB | 退出=%.2f ms | ValidationErrors=%llu",
        bUseGPUDriven ? "GPUDriven" : "Forward",
        bUseClustered ? "Clustered" : "Standard",
        GTIdHash, RTIdHash, RHIIdHash,
        (GTIdHash != RTIdHash && RTIdHash != RHIIdHash && GTIdHash != RHIIdHash) ? "YES" : "NO",
        static_cast<unsigned long long>(VulkanRHI.GetCompletedFramesCount()),
        GPUScene.GetUniqueModelCount(),
        GPUScene.GetUniqueMeshletCount(),
        GPUScene.GetInstanceCount(),
        GPUScene.GetTotalMeshletInstances(),
        RequestedLights,
        LastExecuted, LastCulled,
        static_cast<double>(TransientPool.GetTransientPeakBytes()) / (1024.0 * 1024.0),
        ShutdownMs,
        static_cast<unsigned long long>(ValErrors));

    TransientPool.ResetAll();
    ToneMapPass.Shutdown();
    ClusteredDeferredPass.Shutdown();
    StdDeferredPass.Shutdown();
    CascadedShadowPass.Shutdown();
    GPUDrivenVisPass.Shutdown();
    ForwardVisPass.Shutdown();
    GPUScene.Shutdown();
    RenderScene.Primitives.clear();
    SceneMesh.reset();

    VulkanRHI.Shutdown();
    FTaskGraph::Get().Shutdown();
    SDL_DestroyWindow(Window);
    SDL_Quit();

    return (ValErrors == 0) ? 0 : 5;
}
