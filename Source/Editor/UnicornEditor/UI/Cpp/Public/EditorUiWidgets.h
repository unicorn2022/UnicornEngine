#pragma once

#include "EditorUiStyle.h"
#include <string_view>

namespace EditorUI
{
    enum class EEditorIcon : uint8
    {
        Play,
        Stop,
        Search,
        Close,
        Plus,
        Check,
        Refresh,
        Folder,
        Save,
        Layout,
        Camera,
        Cube,
        Layers,
        Globe,
        Light,
        Sun,
        Grid,
        Rays,
        Sliders,
        Eye,
        EyeOff,
        Translate,
        Rotate,
        Scale,
        Moon,
        Particle,
        Decal,
        Bone,
        Leaf,
        Billboard,
        Glass
    };

    void DrawIcon(EEditorIcon Icon, ImVec2 Center, ImU32 Color, float Size = 0.0f);
    bool DrawLabelEllipsis(ImVec2 LeftCenter, float Width, std::string_view Text, ImU32 Color);

    bool SearchBox(const char* Id, char* Buf, size_t Capacity, const char* Hint);
    bool IconButton(const char* Id, EEditorIcon Icon, const char* Tooltip = nullptr, bool bSelected = false, float Size = 0.0f);
    bool SegmentButton(const char* Label, bool bSelected, float Width = 0.0f, ImU32 ActiveTint = 0u);
    bool SectionHeader(const char* Label, bool bDefaultOpen = true);

    // Reference-style transform vector input with solid colored X (Red) / Y (Green) / Z (Blue) badges
    bool DragFloat3Axis(const char* Label, float Values[3], float Speed = 1.0f, float MinVal = 0.0f, float MaxVal = 0.0f, const char* Fmt = "%.2f");

    // Reference-style KPI stat card (used in ProfilerPanel)
    void DrawKpiCard(
        ImDrawList* DL,
        ImVec2 MinP,
        ImVec2 MaxP,
        const char* Title,
        const char* Value,
        const char* Sub,
        ImU32 ValueCol,
        ImU32 BorderCol = 0u,
        ImU32 BgCol = 0u);

    // Rounded status/tag pill badge; returns rendered width
    float DrawBadgePill(
        ImDrawList* DL,
        ImVec2 Pos,
        const char* Text,
        ImU32 BgCol,
        ImU32 TextCol,
        ImU32 BorderCol = 0u,
        float PadX = 7.0f,
        float PadY = 2.0f);
}
