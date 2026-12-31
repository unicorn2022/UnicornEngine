#pragma once

#include "CoreMinimal.h"
#include "Math/UnicornMath.h"
#include "RDGBuilder.h"

struct SDL_Window;
union SDL_Event;
struct FEngineInitParams;
class UEngine;
class UWorld;
class FDynamicRHI;
class FGPUScene;
class FRenderPipeline;

struct FGameModeContext
{
    UEngine* Engine = nullptr;
    UWorld* World = nullptr;
    FDynamicRHI* RHI = nullptr;
    FGPUScene* GPUScene = nullptr;
    FRenderPipeline* Pipeline = nullptr;
    SDL_Window* Window = nullptr;
    const FEngineInitParams* InitParams = nullptr;
    EPixelFormat OutputFormat = EPixelFormat::R8G8B8A8_SRGB;
    float DpiScale = 1.0f;
};

// Pluggable game host interface for UGameEngine.
// Keeps Unicorn::Engine free of circular dependencies on UI / Audio / Networking / Game modules.
class IGameMode
{
public:
    virtual ~IGameMode() = default;

    // Return false when the game mode procedurally builds or loads its own scene.
    virtual bool ShouldLoadDefaultScene() const { return false; }

    // Return true when the engine should continue handling default free-cam and scene-driven F1~F4 hotkeys.
    virtual bool WantsDefaultSceneControls() const { return false; }

    // Called once on GameThread after VulkanRHI, GPUScene, and RenderPipeline are ready.
    virtual bool OnInitialize(FGameModeContext& Ctx) = 0;

    // Return true if the event was consumed by game UI / input.
    virtual bool OnEvent(FGameModeContext& Ctx, const SDL_Event& Ev)
    {
        (void)Ctx; (void)Ev;
        return false;
    }

    // Called on GameThread every frame before ActiveWorld->Tick() and scene snapshot capture.
    virtual void OnTick(FGameModeContext& Ctx, float DeltaSec, float TimeSec, uint64 FrameIndex) = 0;

    // Called on GameThread AFTER ViewProj is computed and BEFORE ENQUEUE_RENDER_COMMAND.
    // Must capture and return an immutable UI draw snapshot so RenderThread never touches global ImGui state.
    virtual TSharedPtr<const void> OnPrepareUI(FGameModeContext& Ctx, const FMatrix& ViewProj, const FIntPoint& ViewportSize)
    {
        (void)Ctx; (void)ViewProj; (void)ViewportSize;
        return nullptr;
    }

    // Called on RenderThread inside RDG build AFTER Pipeline.BuildFrame(...).
    // Only enqueue the immutable snapshot captured during OnPrepareUI.
    virtual void OnEnqueueUIPass(FRDGBuilder& Builder, FRDGTextureHandle TargetHandle, const FIntPoint& ViewportSize, const TSharedPtr<const void>& UiSnapshot)
    {
        (void)Builder; (void)TargetHandle; (void)ViewportSize; (void)UiSnapshot;
    }

    // Called on GameThread before Pipeline/GPUScene/World teardown.
    virtual void OnShutdown(FGameModeContext& Ctx)
    {
        (void)Ctx;
    }

    // Optional quit signal checked by UGameEngine.
    virtual bool WantsQuit() const { return false; }
};
