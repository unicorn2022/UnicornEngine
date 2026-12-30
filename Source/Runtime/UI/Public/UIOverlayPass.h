#pragma once

#include "GameHudTypes.h"
#include "RDGBuilder.h"

struct SDL_Window;
union SDL_Event;
class FDynamicRHI;

// Standalone UGameEngine ImGui HUD overlay pass (M29-3 / GAP-03).
// Dark-gold / cyan-blue tactical theme; owns an isolated ImGui context only when active.
class FUIOverlayPass final : public IGameHudRenderer
{
public:
    FUIOverlayPass() = default;
    ~FUIOverlayPass() override;

    bool Initialize(SDL_Window* Window, FDynamicRHI& RHI, EPixelFormat OutputFormat);
    void Shutdown();
    bool ProcessEvent(const SDL_Event& Ev);

    void BeginFrame();
    void Render(FGameHudState& State, const FMatrix& ViewProj, const FIntPoint& ViewportSize) override;
    void EndFrameAndEnqueue(FRDGBuilder& Builder, FRDGTextureHandle TargetHandle, const FIntPoint& ViewportSize);

    // Pure CPU 3D -> 2D projection helper (returns false if behind camera).
    static bool ProjectWorldToScreen(
        const FVector& WorldPos,
        const FMatrix& ViewProj,
        const FIntPoint& ViewportSize,
        FVector2D& OutScreenPos);

    bool IsInitialized() const { return bInitialized; }

private:
    void ApplyDarkGoldCyanTheme();

    bool bInitialized = false;
    void* DescriptorPool = nullptr; // VkDescriptorPool
    void* Device = nullptr;         // VkDevice
};
