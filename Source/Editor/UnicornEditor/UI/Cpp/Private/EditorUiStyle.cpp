#include "EditorUiStyle.h"

#include <algorithm>
#include <array>
#include <cmath>

#include <SDL.h>
#include <SDL_syswm.h>

#ifdef _WIN32
#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <windows.h>
#include <dwmapi.h>
#pragma comment(lib, "dwmapi.lib")
#endif

namespace EditorUI
{
    namespace
    {
        FEditorUiStyle GStyle;

        float Scaled(float Value, float Scale) { return Value * Scale; }

        FEditorUiPalette ObsidianPalette()
        {
            return {
                /* Text          */ UiHexRGBA(0xE8EDF5),
                /* TextMuted     */ UiHexRGBA(0x8893A6),
                /* Window        */ UiHexRGBA(0x11141B),
                /* Surface       */ UiHexRGBA(0x161A23),
                /* SurfaceRaised */ UiHexRGBA(0x1D222E),
                /* Canvas        */ UiHexRGBA(0x0E1117),
                /* Border        */ UiHexRGBA(0x262D3D),
                /* BorderStrong  */ UiHexRGBA(0x374157),
                /* Input         */ UiHexRGBA(0x0F1219),
                /* InputHovered  */ UiHexRGBA(0x181E2B),
                /* InputActive   */ UiHexRGBA(0x1E293D),
                /* Accent        */ UiHexRGBA(0x3B82F6),
                /* AccentHovered */ UiHexRGBA(0x60A5FA),
                /* AccentActive  */ UiHexRGBA(0x2563EB),
                /* Success       */ UiHexRGBA(0x10B981),
                /* Warning       */ UiHexRGBA(0xF59E0B),
                /* Error         */ UiHexRGBA(0xEF4444),
                /* Selection     */ UiHexRGBA(0x1E3A6E)
            };
        }

        FEditorUiPalette CastoriceMoonPalette()
        {
            return {
                /* Text          */ UiHexRGBA(0xF2F0FA),
                /* TextMuted     */ UiHexRGBA(0xADA9C4),
                /* Window        */ UiHexRGBA(0x191823),
                /* Surface       */ UiHexRGBA(0x201F2D),
                /* SurfaceRaised */ UiHexRGBA(0x2B293B),
                /* Canvas        */ UiHexRGBA(0x14131D),
                /* Border        */ UiHexRGBA(0x373548),
                /* BorderStrong  */ UiHexRGBA(0x69637E),
                /* Input         */ UiHexRGBA(0x262536),
                /* InputHovered  */ UiHexRGBA(0x353247),
                /* InputActive   */ UiHexRGBA(0x433962),
                /* Accent        */ UiHexRGBA(0xBDA3FF),
                /* AccentHovered */ UiHexRGBA(0xD4BEFF),
                /* AccentActive  */ UiHexRGBA(0x7551AE),
                /* Success       */ UiHexRGBA(0x73DABC),
                /* Warning       */ UiHexRGBA(0xF7BF76),
                /* Error         */ UiHexRGBA(0xFF879E),
                /* Selection     */ UiHexRGBA(0x443662)
            };
        }

        FEditorUiPalette SuzuDarkPalette()
        {
            return {
                /* Text          */ ImVec4(0.90f, 0.93f, 0.97f, 1.00f),
                /* TextMuted     */ ImVec4(0.46f, 0.51f, 0.59f, 1.00f),
                /* Window        */ ImVec4(0.055f, 0.065f, 0.085f, 1.00f),
                /* Surface       */ ImVec4(0.045f, 0.055f, 0.072f, 1.00f),
                /* SurfaceRaised */ ImVec4(0.085f, 0.105f, 0.135f, 1.00f),
                /* Canvas        */ ImVec4(0.038f, 0.046f, 0.060f, 1.00f),
                /* Border        */ ImVec4(0.19f, 0.23f, 0.29f, 0.85f),
                /* BorderStrong  */ ImVec4(0.25f, 0.31f, 0.38f, 1.00f),
                /* Input         */ ImVec4(0.095f, 0.115f, 0.150f, 1.00f),
                /* InputHovered  */ ImVec4(0.135f, 0.180f, 0.225f, 1.00f),
                /* InputActive   */ ImVec4(0.105f, 0.245f, 0.300f, 1.00f),
                /* Accent        */ ImVec4(0.30f, 0.70f, 0.77f, 1.00f),
                /* AccentHovered */ ImVec4(0.43f, 0.86f, 0.91f, 1.00f),
                /* AccentActive  */ ImVec4(0.18f, 0.56f, 0.64f, 1.00f),
                /* Success       */ ImVec4(0.40f, 0.76f, 0.58f, 1.00f),
                /* Warning       */ ImVec4(0.96f, 0.78f, 0.35f, 1.00f),
                /* Error         */ ImVec4(0.96f, 0.35f, 0.30f, 1.00f),
                /* Selection     */ ImVec4(0.16f, 0.36f, 0.44f, 1.00f)
            };
        }

        FEditorUiPalette HighContrastPalette()
        {
            return {
                /* Text          */ ImVec4(1.00f, 1.00f, 1.00f, 1.00f),
                /* TextMuted     */ ImVec4(0.78f, 0.82f, 0.86f, 1.00f),
                /* Window        */ ImVec4(0.00f, 0.00f, 0.00f, 1.00f),
                /* Surface       */ ImVec4(0.03f, 0.03f, 0.04f, 1.00f),
                /* SurfaceRaised */ ImVec4(0.11f, 0.11f, 0.13f, 1.00f),
                /* Canvas        */ ImVec4(0.00f, 0.00f, 0.00f, 1.00f),
                /* Border        */ ImVec4(0.80f, 0.82f, 0.86f, 1.00f),
                /* BorderStrong  */ ImVec4(1.00f, 1.00f, 1.00f, 1.00f),
                /* Input         */ ImVec4(0.08f, 0.08f, 0.10f, 1.00f),
                /* InputHovered  */ ImVec4(0.12f, 0.24f, 0.32f, 1.00f),
                /* InputActive   */ ImVec4(0.00f, 0.38f, 0.48f, 1.00f),
                /* Accent        */ ImVec4(0.00f, 0.86f, 1.00f, 1.00f),
                /* AccentHovered */ ImVec4(0.35f, 0.94f, 1.00f, 1.00f),
                /* AccentActive  */ ImVec4(0.00f, 0.65f, 0.82f, 1.00f),
                /* Success       */ ImVec4(0.25f, 1.00f, 0.50f, 1.00f),
                /* Warning       */ ImVec4(1.00f, 0.86f, 0.10f, 1.00f),
                /* Error         */ ImVec4(1.00f, 0.28f, 0.22f, 1.00f),
                /* Selection     */ ImVec4(0.00f, 0.42f, 0.56f, 1.00f)
            };
        }

        FEditorUiStyle MakeStyle(float Scale, EEditorUiDensity Density, EEditorUiTheme Theme, FEditorUiTypography Type)
        {
            FEditorUiStyle S;
            S.Scale = std::clamp(Scale, 0.75f, 3.0f);
            S.Density = Density;
            S.Theme = Theme;
            S.Type = Type;
            switch (Theme)
            {
            case EEditorUiTheme::CastoriceMoon: S.Colors = CastoriceMoonPalette(); break;
            case EEditorUiTheme::SuzuDark:      S.Colors = SuzuDarkPalette();      break;
            case EEditorUiTheme::HighContrast:  S.Colors = HighContrastPalette();  break;
            case EEditorUiTheme::Obsidian:
            default:                            S.Colors = ObsidianPalette();      break;
            }

            const float DensityScale = (Density == EEditorUiDensity::Compact) ? 0.86f : 1.0f;
            const float L = S.Scale * DensityScale;
            S.Spacing.Xs = Scaled(4.0f, L);
            S.Spacing.Sm = Scaled(6.0f, L);
            S.Spacing.Md = Scaled(8.0f, L);
            S.Spacing.Lg = Scaled(12.0f, L);
            S.Spacing.Xl = Scaled(16.0f, L);
            S.Spacing.PanelPadding = ImVec2(Scaled(10.0f, L), Scaled(8.0f, L));
            S.Spacing.FramePadding = ImVec2(Scaled(8.0f, L), Scaled(4.0f, L));
            S.Spacing.ItemSpacing  = ImVec2(Scaled(7.0f, L), Scaled(5.0f, L));

            S.Metrics.ControlHeight      = Scaled(26.0f, L);
            S.Metrics.SmallControlHeight = Scaled(22.0f, L);
            S.Metrics.Radius             = Scaled(4.0f, S.Scale);
            S.Metrics.PanelRadius        = Scaled(6.0f, S.Scale);
            S.Metrics.Border             = std::max(1.0f, std::round(S.Scale));
            S.Metrics.PropertyLabelWidth = Scaled(112.0f, L);
            S.Metrics.IconSize           = Scaled(15.0f, S.Scale);
            return S;
        }

        const std::array<uint8, 256>& GetSRGBToLinearLUT()
        {
            static const std::array<uint8, 256> LUT = []()
            {
                std::array<uint8, 256> Table{};
                for (uint32 i = 0; i < 256; ++i)
                {
                    const float V = static_cast<float>(i) / 255.0f;
                    const float Lin = (V <= 0.04045f) ? (V / 12.92f) : std::pow((V + 0.055f) / 1.055f, 2.4f);
                    Table[i] = static_cast<uint8>(std::clamp(std::lround(Lin * 255.0f), 0l, 255l));
                }
                return Table;
            }();
            return LUT;
        }

#ifdef _WIN32
        constexpr DWORD KDwmwaUseImmersiveDarkMode = 20;
        constexpr DWORD KDwmwaBorderColor          = 34;
        constexpr DWORD KDwmwaCaptionColor         = 35;
        constexpr DWORD KDwmwaTextColor            = 36;

        COLORREF ToNativeColorRef(const ImVec4& C)
        {
            const auto Ch = [](float V) -> uint32
            {
                return static_cast<uint32>(std::clamp(std::lround(V * 255.0f), 0l, 255l));
            };
            return static_cast<COLORREF>(Ch(C.x) | (Ch(C.y) << 8u) | (Ch(C.z) << 16u));
        }
#endif
    }

    ImVec4 UiHexRGBA(uint32 Hex, float Alpha)
    {
        return ImVec4(
            static_cast<float>((Hex >> 16u) & 0xFFu) / 255.0f,
            static_cast<float>((Hex >> 8u)  & 0xFFu) / 255.0f,
            static_cast<float>( Hex         & 0xFFu) / 255.0f,
            Alpha);
    }

    ImU32 UiHexCol32(uint32 Hex, uint8 Alpha)
    {
        return IM_COL32(
            static_cast<uint8>((Hex >> 16u) & 0xFFu),
            static_cast<uint8>((Hex >> 8u)  & 0xFFu),
            static_cast<uint8>( Hex         & 0xFFu),
            Alpha);
    }

    ImU32 UiStageColor(const FString& StageId, bool bIsNull)
    {
        if (bIsNull) return UiHexCol32(0x2A303E, 210);
        if (StageId == "SkeletalSkinning")       return UiHexCol32(0x4F46E5);
        if (StageId == "DynamicWind")            return UiHexCol32(0x14B8A6);
        if (StageId == "GPUSceneUpdate")         return UiHexCol32(0x6366F1);
        if (StageId == "Visibility")             return UiHexCol32(0x2563EB);
        if (StageId == "DeferredDecal")          return UiHexCol32(0xDB2777);
        if (StageId == "Shadow")                 return UiHexCol32(0xD97706);
        if (StageId == "DeferredLighting")       return UiHexCol32(0xEA580C);
        if (StageId == "RayTracingCore")         return UiHexCol32(0xEA580C);
        if (StageId == "GlobalIllumination")     return UiHexCol32(0x16A34A);
        if (StageId == "GIDenoiser")             return UiHexCol32(0x10B981);
        if (StageId == "SpecularReflection")     return UiHexCol32(0x0EA5E9);
        if (StageId == "RayTracingDenoiser")     return UiHexCol32(0x10B981);
        if (StageId == "LightingComposite")      return UiHexCol32(0x0891B2);
        if (StageId == "RayTracingAccumulation") return UiHexCol32(0x0891B2);
        if (StageId == "SkyAndCloud")            return UiHexCol32(0x7C3AED);
        if (StageId == "ParticleSimulation")     return UiHexCol32(0x9333EA);
        if (StageId == "Translucency")           return UiHexCol32(0x0284C7);
        if (StageId == "ParticleAndBillboard")   return UiHexCol32(0x7C3AED);
        if (StageId == "TemporalAA")             return UiHexCol32(0x3B82F6);
        if (StageId == "AccumulationDoF")        return UiHexCol32(0xEC4899);
        if (StageId == "EyeAdaptation")          return UiHexCol32(0xEAB308);
        if (StageId == "SPDBloom")               return UiHexCol32(0xF97316);
        if (StageId == "PostProcess")            return UiHexCol32(0x475569);
        if (StageId == "EditorUI")               return UiHexCol32(0xEC4899);
        if (StageId == "Debug")                  return UiHexCol32(0x06B6D4);
        return UiHexCol32(0x3B82F6);
    }

    ImU32 UiStageColorMuted(const FString& StageId, uint8 Alpha)
    {
        const ImU32 C = UiStageColor(StageId, false);
        return (C & 0x00FFFFFFu) | (static_cast<ImU32>(Alpha) << 24u);
    }

    void InitializeEditorUiStyle(float DpiScale)
    {
        GStyle = MakeStyle(DpiScale, EEditorUiDensity::Regular, EEditorUiTheme::Obsidian, GStyle.Type);
        ApplyEditorUiStyle();
    }

    void SetEditorUiFonts(ImFont* Body, ImFont* Heading, ImFont* Monospace)
    {
        GStyle.Type.Body      = Body;
        GStyle.Type.Heading   = Heading ? Heading : Body;
        GStyle.Type.Monospace = Monospace ? Monospace : Body;
    }

    void ApplyEditorUiStyle()
    {
        ImGuiStyle& S = ImGui::GetStyle();
        const FEditorUiPalette& C = GStyle.Colors;
        const float Scale = GStyle.Scale;

        S.WindowPadding     = GStyle.Spacing.PanelPadding;
        S.FramePadding      = GStyle.Spacing.FramePadding;
        S.CellPadding       = ImVec2(GStyle.Spacing.Md, GStyle.Spacing.Sm);
        S.ItemSpacing       = GStyle.Spacing.ItemSpacing;
        S.ItemInnerSpacing  = ImVec2(GStyle.Spacing.Sm, GStyle.Spacing.Xs);
        S.IndentSpacing     = 14.0f * Scale;
        S.ScrollbarSize     = 9.0f * Scale;
        S.GrabMinSize       = 8.0f * Scale;

        S.WindowRounding    = GStyle.Metrics.PanelRadius;
        S.ChildRounding     = 5.0f * Scale;
        S.PopupRounding     = 7.0f * Scale;
        S.FrameRounding     = GStyle.Metrics.Radius;
        S.ScrollbarRounding = 6.0f * Scale;
        S.GrabRounding      = GStyle.Metrics.Radius;
        S.TabRounding       = 0.0f;
        S.WindowMenuButtonPosition = ImGuiDir_Right;

        S.WindowBorderSize        = GStyle.Metrics.Border;
        S.ChildBorderSize         = GStyle.Metrics.Border;
        S.PopupBorderSize         = GStyle.Metrics.Border;
        S.FrameBorderSize         = GStyle.Metrics.Border;
        S.TabBorderSize           = 0.0f;
        S.WindowTitleAlign        = ImVec2(0.02f, 0.5f);
        S.SeparatorTextBorderSize = GStyle.Metrics.Border;
        S.SeparatorTextAlign      = ImVec2(0.0f, 0.5f);
        S.SeparatorTextPadding    = ImVec2(GStyle.Spacing.Md, GStyle.Spacing.Xs);

        ImVec4* Col = S.Colors;
        Col[ImGuiCol_Text]                 = C.Text;
        Col[ImGuiCol_TextDisabled]         = C.TextMuted;
        Col[ImGuiCol_WindowBg]             = C.Window;
        Col[ImGuiCol_ChildBg]              = C.Surface;
        Col[ImGuiCol_PopupBg]              = C.Surface;
        Col[ImGuiCol_Border]               = C.Border;
        Col[ImGuiCol_BorderShadow]         = ImVec4(0.0f, 0.0f, 0.0f, 0.0f);
        Col[ImGuiCol_FrameBg]              = C.Input;
        Col[ImGuiCol_FrameBgHovered]       = C.InputHovered;
        Col[ImGuiCol_FrameBgActive]        = C.InputActive;
        Col[ImGuiCol_TitleBg]              = C.Surface;
        Col[ImGuiCol_TitleBgActive]        = C.SurfaceRaised;
        Col[ImGuiCol_TitleBgCollapsed]     = C.Surface;
        Col[ImGuiCol_MenuBarBg]            = C.Window;
        Col[ImGuiCol_ScrollbarBg]          = C.Window;
        Col[ImGuiCol_ScrollbarGrab]        = C.BorderStrong;
        Col[ImGuiCol_ScrollbarGrabHovered] = C.TextMuted;
        Col[ImGuiCol_ScrollbarGrabActive]  = C.Accent;
        Col[ImGuiCol_CheckMark]            = C.Text;
        Col[ImGuiCol_SliderGrab]           = C.Accent;
        Col[ImGuiCol_SliderGrabActive]     = C.AccentHovered;
        Col[ImGuiCol_Button]               = C.SurfaceRaised;
        Col[ImGuiCol_ButtonHovered]        = C.InputHovered;
        Col[ImGuiCol_ButtonActive]         = C.Selection;
        Col[ImGuiCol_Header]               = C.Selection;
        Col[ImGuiCol_HeaderHovered]        = C.InputHovered;
        Col[ImGuiCol_HeaderActive]         = C.AccentActive;
        Col[ImGuiCol_Separator]            = C.Border;
        Col[ImGuiCol_SeparatorHovered]     = C.Accent;
        Col[ImGuiCol_SeparatorActive]      = C.AccentHovered;
        Col[ImGuiCol_ResizeGrip]           = ImVec4(C.Accent.x, C.Accent.y, C.Accent.z, 0.20f);
        Col[ImGuiCol_ResizeGripHovered]    = ImVec4(C.Accent.x, C.Accent.y, C.Accent.z, 0.65f);
        Col[ImGuiCol_ResizeGripActive]     = C.AccentHovered;
        Col[ImGuiCol_Tab]                  = C.Surface;
        Col[ImGuiCol_TabHovered]           = C.InputHovered;
        Col[ImGuiCol_TabActive]            = C.SurfaceRaised;
        Col[ImGuiCol_TabUnfocused]         = C.Surface;
        Col[ImGuiCol_TabUnfocusedActive]   = C.SurfaceRaised;
        Col[ImGuiCol_DockingPreview]       = ImVec4(C.Accent.x, C.Accent.y, C.Accent.z, 0.45f);
        Col[ImGuiCol_DockingEmptyBg]       = C.Canvas;
        Col[ImGuiCol_PlotLines]            = C.AccentHovered;
        Col[ImGuiCol_PlotLinesHovered]     = C.Warning;
        Col[ImGuiCol_PlotHistogram]        = C.Accent;
        Col[ImGuiCol_PlotHistogramHovered] = C.AccentHovered;
        Col[ImGuiCol_TableHeaderBg]        = C.SurfaceRaised;
        Col[ImGuiCol_TableBorderStrong]    = C.BorderStrong;
        Col[ImGuiCol_TableBorderLight]     = C.Border;
        Col[ImGuiCol_TableRowBg]           = ImVec4(0.0f, 0.0f, 0.0f, 0.0f);
        Col[ImGuiCol_TableRowBgAlt]        = ImVec4(C.SurfaceRaised.x, C.SurfaceRaised.y, C.SurfaceRaised.z, 0.40f);
        Col[ImGuiCol_TextSelectedBg]       = C.Selection;
        Col[ImGuiCol_DragDropTarget]       = C.Warning;
        Col[ImGuiCol_NavHighlight]         = C.AccentHovered;
        Col[ImGuiCol_ModalWindowDimBg]     = ImVec4(0.02f, 0.03f, 0.05f, 0.72f);
    }

    void SetEditorUiTheme(EEditorUiTheme Theme)
    {
        if (GStyle.Theme == Theme) return;
        GStyle = MakeStyle(GStyle.Scale, GStyle.Density, Theme, GStyle.Type);
        ApplyEditorUiStyle();
    }

    void SetEditorUiDensity(EEditorUiDensity Density)
    {
        if (GStyle.Density == Density) return;
        GStyle = MakeStyle(GStyle.Scale, Density, GStyle.Theme, GStyle.Type);
        ApplyEditorUiStyle();
    }

    void SetEditorUiScale(float Scale)
    {
        const float Clamped = std::clamp(Scale, 0.75f, 3.0f);
        if (std::abs(Clamped - GStyle.Scale) < 0.001f) return;
        GStyle = MakeStyle(Clamped, GStyle.Density, GStyle.Theme, GStyle.Type);
        ApplyEditorUiStyle();
    }

    const FEditorUiStyle& GetEditorUiStyle()     { return GStyle; }
    const FEditorUiPalette& GetEditorUiPalette() { return GStyle.Colors; }
    EEditorUiTheme GetEditorUiTheme()            { return GStyle.Theme; }
    EEditorUiDensity GetEditorUiDensity()        { return GStyle.Density; }
    float GetEditorUiScale()                     { return GStyle.Scale; }

    void UpdateNativeWindowChrome(SDL_Window* Window)
    {
#ifdef _WIN32
        if (!Window) return;
        SDL_SysWMinfo Info{};
        SDL_VERSION(&Info.version);
        if (!SDL_GetWindowWMInfo(Window, &Info) || Info.subsystem != SDL_SYSWM_WINDOWS) return;
        const HWND Hwnd = Info.info.win.window;
        if (!Hwnd) return;

        const FEditorUiPalette& C = GStyle.Colors;
        const float Luma = 0.2126f * C.Window.x + 0.7152f * C.Window.y + 0.0722f * C.Window.z;
        const BOOL bDarkMode = (Luma < 0.5f) ? TRUE : FALSE;
        const COLORREF Caption = ToNativeColorRef(C.Window);
        const COLORREF Border  = ToNativeColorRef(C.BorderStrong);
        const COLORREF Text    = ToNativeColorRef(C.Text);

        DwmSetWindowAttribute(Hwnd, KDwmwaUseImmersiveDarkMode, &bDarkMode, sizeof(bDarkMode));
        DwmSetWindowAttribute(Hwnd, KDwmwaCaptionColor, &Caption, sizeof(Caption));
        DwmSetWindowAttribute(Hwnd, KDwmwaBorderColor, &Border, sizeof(Border));
        DwmSetWindowAttribute(Hwnd, KDwmwaTextColor, &Text, sizeof(Text));
#else
        (void)Window;
#endif
    }

    void ConvertImDrawDataSRGBToLinear(ImDrawData* DrawData)
    {
        if (!DrawData || !DrawData->Valid) return;
        const auto& LUT = GetSRGBToLinearLUT();
        for (int li = 0; li < DrawData->CmdListsCount; ++li)
        {
            ImDrawList* DL = DrawData->CmdLists[li];
            if (!DL) continue;
            ImDrawVert* Vtx = DL->VtxBuffer.Data;
            const int Count = DL->VtxBuffer.Size;
            for (int vi = 0; vi < Count; ++vi)
            {
                const ImU32 C = Vtx[vi].col;
                const uint8 R = LUT[(C >> IM_COL32_R_SHIFT) & 0xFFu];
                const uint8 G = LUT[(C >> IM_COL32_G_SHIFT) & 0xFFu];
                const uint8 B = LUT[(C >> IM_COL32_B_SHIFT) & 0xFFu];
                const uint8 A = static_cast<uint8>((C >> IM_COL32_A_SHIFT) & 0xFFu);
                Vtx[vi].col = IM_COL32(R, G, B, A);
            }
        }
    }
}
