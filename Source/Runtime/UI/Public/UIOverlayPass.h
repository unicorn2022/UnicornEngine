#pragma once

#include "GameHudTypes.h"
#include "RDGBuilder.h"

#include <functional>

struct SDL_Window;
union SDL_Event;
class FDynamicRHI;

struct FUITextureHandle
{
    void* ImGuiTexId = nullptr; // VkDescriptorSet cast to ImTextureID
    uint32 Width = 0;
    uint32 Height = 0;
    bool IsValid() const { return ImGuiTexId != nullptr && Width > 0 && Height > 0; }
};

// Standalone UGameEngine ImGui HUD overlay pass (M29-3 / M32).
// Dark-gold / cyan-blue tactical theme with Simplified Chinese font loading,
// native DPI scaling, real Vulkan queue binding, and custom texture/callback support.
class FUIOverlayPass final : public IGameHudRenderer
{
public:
    using FCustomDrawFn = std::function<void(const FMatrix& ViewProj, const FIntPoint& ViewportSize)>;
    using FUIDrawSnapshotRef = TSharedPtr<const void>;

    FUIOverlayPass() = default;
    ~FUIOverlayPass() override;

    bool Initialize(SDL_Window* Window, FDynamicRHI& RHI, EPixelFormat OutputFormat, float DpiScale = 1.0f);
    void Shutdown();
    bool ProcessEvent(const SDL_Event& Ev);

    // Load a PNG/JPG/BMP image through FTextureImporter and register it as an ImGui texture.
    // Call during initialization (GameThread); automatically released in Shutdown().
    FUITextureHandle LoadTextureFromFile(const FString& FilePath, bool bSRGB = true);

    void BeginFrame();
    void Render(FGameHudState& State, const FMatrix& ViewProj, const FIntPoint& ViewportSize) override;
    void RenderCustom(const FCustomDrawFn& DrawFn, const FMatrix& ViewProj, const FIntPoint& ViewportSize);
    // GameThread-only: calls ImGui::Render() and returns an immutable cloned draw snapshot.
    FUIDrawSnapshotRef EndFrameCaptureSnapshot();
    // RenderThread-safe: never touches global ImGui context, only replays the immutable snapshot.
    void EnqueueSnapshot(FRDGBuilder& Builder, FRDGTextureHandle TargetHandle, const FIntPoint& ViewportSize, const FUIDrawSnapshotRef& Snapshot);
    // Convenience single-threaded helper (do NOT call from RenderThread during pipelined execution).
    void EndFrameAndEnqueue(FRDGBuilder& Builder, FRDGTextureHandle TargetHandle, const FIntPoint& ViewportSize);

    // Pure CPU 3D -> 2D projection helper (returns false if behind camera).
    static bool ProjectWorldToScreen(
        const FVector& WorldPos,
        const FMatrix& ViewProj,
        const FIntPoint& ViewportSize,
        FVector2D& OutScreenPos);

    bool IsInitialized() const { return bInitialized; }
    bool IsTargetSRGB() const { return bTargetIsSRGB; }
    float GetDpiScale() const { return CachedDpiScale; }
    void* GetTitleFont() const { return TitleFont; }
    void* GetBodyFont() const { return BodyFont; }
    void* GetSmallFont() const { return SmallFont; }
    void* GetDisplayFont() const { return DisplayFont ? DisplayFont : TitleFont; }
    void* GetNumeralFont() const { return NumeralFont ? NumeralFont : TitleFont; }

private:
    void ApplyDarkGoldCyanTheme(float DpiScale, bool bTargetIsSRGB);
    void LoadChineseFonts(float DpiScale);

    struct FLoadedUITexture
    {
        FRHITextureRef Texture;
        void* Sampler = nullptr; // VkSampler
        void* DescSet = nullptr; // VkDescriptorSet
    };

    bool bInitialized = false;
    bool bTargetIsSRGB = false;
    float CachedDpiScale = 1.0f;
    FDynamicRHI* OwnerRHI = nullptr;
    void* DescriptorPool = nullptr; // VkDescriptorPool
    void* Device = nullptr;         // VkDevice
    void* BodyFont = nullptr;       // ImFont*
    void* TitleFont = nullptr;      // ImFont*
    void* SmallFont = nullptr;      // ImFont*
    void* DisplayFont = nullptr;    // ImFont* (serif display font)
    void* NumeralFont = nullptr;    // ImFont* (serif numeral/Roman font, ASCII only)
    TArray<uint16> FontGlyphRanges;
    TArray<uint16> FullCjkGlyphRanges;
    TArray<FLoadedUITexture> LoadedTextures;
};
