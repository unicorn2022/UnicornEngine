#pragma once

#include "CoreMinimal.h"
#include <imgui.h>
#include <cstdint>

struct SDL_Window;

namespace EditorUI
{
    enum class EEditorUiTheme : uint8
    {
        Obsidian = 0,       // Default: deep obsidian + high-contrast cobalt blue (reference style)
        CastoriceMoon,      // Ported from SuzuEngine Castorice dark moon palette
        SuzuDark,           // Ported from SuzuEngine dark cyan-slate palette
        HighContrast        // High contrast accessibility palette
    };

    enum class EEditorUiDensity : uint8
    {
        Regular = 0,
        Compact
    };

    struct FEditorUiPalette
    {
        ImVec4 Text;
        ImVec4 TextMuted;
        ImVec4 Window;
        ImVec4 Surface;
        ImVec4 SurfaceRaised;
        ImVec4 Canvas;
        ImVec4 Border;
        ImVec4 BorderStrong;
        ImVec4 Input;
        ImVec4 InputHovered;
        ImVec4 InputActive;
        ImVec4 Accent;
        ImVec4 AccentHovered;
        ImVec4 AccentActive;
        ImVec4 Success;
        ImVec4 Warning;
        ImVec4 Error;
        ImVec4 Selection;
    };

    struct FEditorUiTypography
    {
        ImFont* Body = nullptr;
        ImFont* Heading = nullptr;
        ImFont* Monospace = nullptr;
        float BodySize = 15.5f;
        float HeadingSize = 16.5f;
        float MonospaceSize = 14.0f;
    };

    struct FEditorUiSpacing
    {
        float Xs = 4.0f;
        float Sm = 6.0f;
        float Md = 8.0f;
        float Lg = 12.0f;
        float Xl = 16.0f;
        ImVec2 PanelPadding{ 10.0f, 8.0f };
        ImVec2 FramePadding{ 8.0f, 4.0f };
        ImVec2 ItemSpacing{ 7.0f, 5.0f };
    };

    struct FEditorUiMetrics
    {
        float ControlHeight = 26.0f;
        float SmallControlHeight = 22.0f;
        float Radius = 4.0f;
        float PanelRadius = 6.0f;
        float Border = 1.0f;
        float PropertyLabelWidth = 112.0f;
        float IconSize = 15.0f;
    };

    struct FEditorUiStyle
    {
        float Scale = 1.0f;
        EEditorUiDensity Density = EEditorUiDensity::Regular;
        EEditorUiTheme Theme = EEditorUiTheme::Obsidian;
        FEditorUiPalette Colors{};
        FEditorUiTypography Type{};
        FEditorUiSpacing Spacing{};
        FEditorUiMetrics Metrics{};
    };

    void InitializeEditorUiStyle(float DpiScale = 1.0f);
    void SetEditorUiFonts(ImFont* Body, ImFont* Heading, ImFont* Monospace);
    void ApplyEditorUiStyle();

    void SetEditorUiTheme(EEditorUiTheme Theme);
    void SetEditorUiDensity(EEditorUiDensity Density);
    void SetEditorUiScale(float Scale);

    const FEditorUiStyle& GetEditorUiStyle();
    const FEditorUiPalette& GetEditorUiPalette();
    EEditorUiTheme GetEditorUiTheme();
    EEditorUiDensity GetEditorUiDensity();
    float GetEditorUiScale();

    // Win32 DWM dark/themed window caption & border chrome (ported from SuzuEngine)
    void UpdateNativeWindowChrome(SDL_Window* Window);

    // Hex sRGB color helpers
    ImVec4 UiHexRGBA(uint32 Hex, float Alpha = 1.0f);
    ImU32  UiHexCol32(uint32 Hex, uint8 Alpha = 255);

    // Gem-tone stage header color palette matching reference graphs
    ImU32  UiStageColor(const FString& StageId, bool bIsNull = false);
    ImU32  UiStageColorMuted(const FString& StageId, uint8 Alpha = 255);

    // Converts all ImDrawData vertex RGB colors from sRGB to Linear in-place using a 256-entry LUT.
    // Fixes washed-out/milky ImGui rendering on B8G8R8A8_SRGB swapchains without breaking ViewportRT textures.
    void ConvertImDrawDataSRGBToLinear(ImDrawData* DrawData);
}
