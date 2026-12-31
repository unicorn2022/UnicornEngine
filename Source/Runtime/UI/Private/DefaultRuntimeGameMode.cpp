#include "DefaultRuntimeGameMode.h"
#include "Engine.h"

#include <SDL.h>

bool FDefaultRuntimeGameMode::OnInitialize(FGameModeContext& Ctx)
{
    // Skip ImGui overlay completely during headless automated smoke / golden regression runs.
    if (Ctx.InitParams && (Ctx.InitParams->SmokeFrames > 0 || !Ctx.InitParams->DumpFramePath.empty()))
    {
        bUiEnabled = false;
        return true;
    }
    if (!Ctx.Window || !Ctx.RHI)
    {
        bUiEnabled = false;
        return true;
    }
    bUiEnabled = UIOverlay.Initialize(Ctx.Window, *Ctx.RHI, Ctx.OutputFormat, Ctx.DpiScale);
    return true;
}

bool FDefaultRuntimeGameMode::OnEvent(FGameModeContext& Ctx, const SDL_Event& Ev)
{
    (void)Ctx;
    if (!bUiEnabled) return false;

    if (Ev.type == SDL_KEYDOWN && Ev.key.repeat == 0 && Ev.key.keysym.sym == SDLK_ESCAPE)
    {
        EscMenu.Toggle();
        if (EscMenu.IsOpen())
        {
            SDL_SetRelativeMouseMode(SDL_FALSE);
        }
        return true;
    }

    if (EscMenu.IsOpen())
    {
        UIOverlay.ProcessEvent(Ev);
        return true;
    }
    return false;
}

void FDefaultRuntimeGameMode::OnTick(FGameModeContext& /*Ctx*/, float /*DeltaSec*/, float /*TimeSec*/, uint64 /*FrameIndex*/)
{
}

TSharedPtr<const void> FDefaultRuntimeGameMode::OnPrepareUI(FGameModeContext& Ctx, const FMatrix& ViewProj, const FIntPoint& ViewportSize)
{
    if (!bUiEnabled || !UIOverlay.IsInitialized() || !EscMenu.IsOpen())
    {
        return nullptr;
    }

    FEngineEscMenuOptions Opts;
    Opts.AppTitle = (Ctx.InitParams && Ctx.InitParams->bPIEMode) ? "UnicornEngine [PIE]" : "UnicornEngine";
    Opts.bHideDefaultCameraControls = false;
    Opts.bShowWindowResolutionControls = true;
    Opts.OnClose = [this]() { EscMenu.SetOpen(false); };
    Opts.OnQuit = [this]() { bWantsQuit = true; };
    Opts.OnSceneTitleDirty = [&Ctx]() {
        if (Ctx.Engine)
        {
            static_cast<UGameEngine*>(Ctx.Engine)->UpdateSceneDrivenWindowTitle();
        }
    };

    UIOverlay.BeginFrame();
    UIOverlay.RenderCustom([&](const FMatrix& /*VP*/, const FIntPoint& Sz) {
        EscMenu.Render(UIOverlay, Ctx, Sz, Opts);
    }, ViewProj, ViewportSize);
    return UIOverlay.EndFrameCaptureSnapshot();
}

void FDefaultRuntimeGameMode::OnEnqueueUIPass(FRDGBuilder& Builder, FRDGTextureHandle TargetHandle, const FIntPoint& ViewportSize, const TSharedPtr<const void>& UiSnapshot)
{
    if (UiSnapshot && bUiEnabled && UIOverlay.IsInitialized())
    {
        UIOverlay.EnqueueSnapshot(Builder, TargetHandle, ViewportSize, UiSnapshot);
    }
}

void FDefaultRuntimeGameMode::OnShutdown(FGameModeContext& /*Ctx*/)
{
    if (bUiEnabled)
    {
        UIOverlay.Shutdown();
        bUiEnabled = false;
    }
}
