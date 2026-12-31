#pragma once

#include "CoreMinimal.h"
#include "GameMode.h"
#include "Math/UnicornMath.h"

#include <functional>

class FUIOverlayPass;

enum class EEscMenuCategory : uint8
{
    RenderSettings = 0,
    GameSettings   = 1,
    Resources      = 2,
    Exit           = 3
};

struct FEngineEscMenuOptions
{
    FString AppTitle = "UnicornEngine";
    bool bHideDefaultCameraControls = false;
    bool bShowWindowResolutionControls = true;
    // Optional game-specific settings drawn at the top of the Game Settings tab.
    std::function<void()> DrawCustomGameSettings;
    // Optional callback to return to a game's main menu (shown inside Exit tab when set).
    std::function<void()> OnReturnToMainMenu;
    // Called when the user closes the menu via "Continue" button.
    std::function<void()> OnClose;
    // Called when the user clicks "Quit Game / Exit PIE".
    std::function<void()> OnQuit;
    // Optional callback fired when the menu modifies scene state affecting window title.
    std::function<void()> OnSceneTitleDirty;
};

// Unified Engine-level ESC Pause & Settings Menu (4 top-level lists):
//   1. 渲染配置 (Render Settings)
//   2. 游戏配置 (Game & Scene Settings + custom game extension hook)
//   3. 当前资源 (Live VRAM / GPU / RDG / Scene resources)
//   4. 退出游戏 (Continue / Return to Menu / Quit)
class FEngineEscMenu
{
public:
    bool IsOpen() const { return bOpen; }
    void SetOpen(bool bInOpen) { bOpen = bInOpen; }
    void Toggle() { bOpen = !bOpen; }

    EEscMenuCategory GetCategory() const { return Category; }
    void SetCategory(EEscMenuCategory InCat) { Category = InCat; }

    void Render(
        FUIOverlayPass& UI,
        FGameModeContext& Ctx,
        const FIntPoint& ViewportSize,
        const FEngineEscMenuOptions& Options);

private:
    void DrawRenderSettingsTab(FGameModeContext& Ctx, const FEngineEscMenuOptions& Options);
    void DrawGameSettingsTab(FGameModeContext& Ctx, const FEngineEscMenuOptions& Options);
    void DrawResourcesTab(FGameModeContext& Ctx, const FIntPoint& ViewportSize);
    void DrawExitTab(FGameModeContext& Ctx, const FEngineEscMenuOptions& Options, float Scale);

    bool bOpen = false;
    EEscMenuCategory Category = EEscMenuCategory::RenderSettings;
};
