#pragma once

#include "GameMode.h"
#include "UIOverlayPass.h"
#include "EngineEscMenu.h"

// Default runtime GameMode attached to UnicornGame (standalone & PIE).
// Provides the unified 4-list Engine ESC menu while keeping headless smoke/dump runs
// completely free of ImGui initialization and draw overhead.
class FDefaultRuntimeGameMode final : public IGameMode
{
public:
    bool ShouldLoadDefaultScene() const override { return true; }
    bool WantsDefaultSceneControls() const override { return !EscMenu.IsOpen(); }
    bool OnInitialize(FGameModeContext& Ctx) override;
    bool OnEvent(FGameModeContext& Ctx, const SDL_Event& Ev) override;
    void OnTick(FGameModeContext& Ctx, float DeltaSec, float TimeSec, uint64 FrameIndex) override;
    TSharedPtr<const void> OnPrepareUI(FGameModeContext& Ctx, const FMatrix& ViewProj, const FIntPoint& ViewportSize) override;
    void OnEnqueueUIPass(FRDGBuilder& Builder, FRDGTextureHandle TargetHandle, const FIntPoint& ViewportSize, const TSharedPtr<const void>& UiSnapshot) override;
    void OnShutdown(FGameModeContext& Ctx) override;
    bool WantsQuit() const override { return bWantsQuit; }

private:
    FUIOverlayPass UIOverlay;
    FEngineEscMenu EscMenu;
    bool bUiEnabled = false;
    bool bWantsQuit = false;
};
