#include "EditorUiWidgets.h"
#include <imgui_internal.h>
#include <algorithm>
#include <cmath>
#include <cstdio>

namespace EditorUI
{
    void DrawIcon(EEditorIcon Icon, ImVec2 Center, ImU32 Color, float Size)
    {
        ImDrawList* DL = ImGui::GetWindowDrawList();
        const float S = (Size > 0.0f ? Size : GetEditorUiStyle().Metrics.IconSize) / 20.0f;
        const float Stroke = std::max(1.1f, 1.55f * S);
        const auto P = [&](float X, float Y) { return ImVec2(Center.x + (X - 10.0f) * S, Center.y + (Y - 10.0f) * S); };
        const auto Line = [&](float X0, float Y0, float X1, float Y1) { DL->AddLine(P(X0, Y0), P(X1, Y1), Color, Stroke); };
        const auto Box = [&](float X0, float Y0, float X1, float Y1) { DL->AddRect(P(X0, Y0), P(X1, Y1), Color, S, 0, Stroke); };
        const auto Circle = [&](float X, float Y, float R) { DL->AddCircle(P(X, Y), R * S, Color, 20, Stroke); };
        const auto Poly = [&](std::initializer_list<ImVec2> Pts, bool bClosed = false)
        {
            for (const auto& V : Pts) DL->PathLineTo(P(V.x, V.y));
            DL->PathStroke(Color, bClosed ? ImDrawFlags_Closed : 0, Stroke);
        };

        switch (Icon)
        {
        case EEditorIcon::Play:
            DL->AddTriangleFilled(P(6, 4), P(6, 16), P(16.5f, 10), Color);
            break;
        case EEditorIcon::Stop:
            DL->AddRectFilled(P(5.5f, 5.5f), P(14.5f, 14.5f), Color, 1.5f * S);
            break;
        case EEditorIcon::Search:
            Circle(8.5f, 8.5f, 5.2f);
            Line(12.3f, 12.3f, 17.2f, 17.2f);
            break;
        case EEditorIcon::Close:
            Line(5, 5, 15, 15);
            Line(5, 15, 15, 5);
            break;
        case EEditorIcon::Plus:
            Line(4, 10, 16, 10);
            Line(10, 4, 10, 16);
            break;
        case EEditorIcon::Check:
            Poly({ { 3.5f, 10.5f }, { 8.0f, 15.0f }, { 16.5f, 5.5f } });
            break;
        case EEditorIcon::Refresh:
            DL->PathArcTo(P(10, 10), 6.5f * S, -0.25f, 4.7f, 18);
            DL->PathStroke(Color, 0, Stroke);
            Poly({ { 6, 1.5f }, { 10, 3.5f }, { 7, 7 } });
            break;
        case EEditorIcon::Folder:
            Poly({ { 2.5f, 16 }, { 2.5f, 4.5f }, { 8, 4.5f }, { 10, 6.5f }, { 17, 6.5f }, { 17, 9.5f } });
            Poly({ { 2.5f, 16 }, { 5, 9.5f }, { 18.5f, 9.5f }, { 16, 16 } }, true);
            break;
        case EEditorIcon::Save:
            Poly({ { 16.5f, 16.5f }, { 16.5f, 6 }, { 13, 2.5f }, { 3.5f, 2.5f }, { 3.5f, 16.5f } }, true);
            Poly({ { 6, 2.5f }, { 6, 7.5f }, { 13, 7.5f }, { 13, 2.5f } });
            Poly({ { 6.5f, 16.5f }, { 6.5f, 12 }, { 13.5f, 12 }, { 13.5f, 16.5f } });
            break;
        case EEditorIcon::Layout:
            Box(2.5f, 3.5f, 17.5f, 16.5f);
            Line(2.5f, 7.5f, 17.5f, 7.5f);
            Line(8, 7.5f, 8, 16.5f);
            break;
        case EEditorIcon::Camera:
            Poly({ { 2.5f, 6.5f }, { 6, 6.5f }, { 8, 3.5f }, { 12, 3.5f }, { 14, 6.5f }, { 17.5f, 6.5f }, { 17.5f, 16.5f }, { 2.5f, 16.5f } }, true);
            Circle(10, 11.2f, 3.0f);
            break;
        case EEditorIcon::Cube:
            Poly({ { 10, 2 }, { 17.5f, 6 }, { 17.5f, 14 }, { 10, 18 }, { 2.5f, 14 }, { 2.5f, 6 } }, true);
            Poly({ { 2.5f, 6 }, { 10, 10 }, { 17.5f, 6 } });
            Line(10, 10, 10, 18);
            break;
        case EEditorIcon::Layers:
            Poly({ { 2, 6.5f }, { 10, 2.5f }, { 18, 6.5f }, { 10, 10.5f } }, true);
            Poly({ { 2, 10.5f }, { 10, 14.5f }, { 18, 10.5f } });
            Poly({ { 2, 14.5f }, { 10, 18.0f }, { 18, 14.5f } });
            break;
        case EEditorIcon::Globe:
            Circle(10, 10, 7.5f);
            Line(2.5f, 10, 17.5f, 10);
            DL->AddBezierCubic(P(10, 2.5f), P(5.5f, 6), P(5.5f, 14), P(10, 17.5f), Color, Stroke);
            DL->AddBezierCubic(P(10, 2.5f), P(14.5f, 6), P(14.5f, 14), P(10, 17.5f), Color, Stroke);
            break;
        case EEditorIcon::Light:
            DL->AddCircleFilled(P(10, 9), 3.6f * S, Color);
            Line(8, 14.5f, 12, 14.5f);
            Line(8.5f, 17, 11.5f, 17);
            break;
        case EEditorIcon::Sun:
            Circle(10, 10, 3.8f);
            for (int i = 0; i < 8; ++i)
            {
                const float A = static_cast<float>(i) * (3.14159265f * 0.25f);
                const float Cx = std::cos(A), Sy = std::sin(A);
                Line(10.0f + 6.0f * Cx, 10.0f + 6.0f * Sy, 10.0f + 8.4f * Cx, 10.0f + 8.4f * Sy);
            }
            break;
        case EEditorIcon::Grid:
            Box(3, 3, 9, 9);
            Box(11, 3, 17, 9);
            Box(3, 11, 9, 17);
            Box(11, 11, 17, 17);
            break;
        case EEditorIcon::Rays:
            Poly({ { 2.5f, 15.5f }, { 8, 4.5f }, { 13, 13.5f }, { 17.5f, 5 } });
            DL->AddCircleFilled(P(2.5f, 15.5f), 1.8f * S, Color);
            DL->AddCircleFilled(P(8, 4.5f), 1.8f * S, Color);
            DL->AddCircleFilled(P(13, 13.5f), 1.8f * S, Color);
            DL->AddCircleFilled(P(17.5f, 5), 1.8f * S, Color);
            break;
        case EEditorIcon::Sliders:
            for (int Y : { 4, 10, 16 })
            {
                const float X = (Y == 10) ? 13.0f : 7.0f;
                Line(2.5f, static_cast<float>(Y), X - 2.0f, static_cast<float>(Y));
                Circle(X, static_cast<float>(Y), 2.0f);
                Line(X + 2.0f, static_cast<float>(Y), 17.5f, static_cast<float>(Y));
            }
            break;
        case EEditorIcon::Eye:
            DL->AddBezierCubic(P(2, 10), P(5.5f, 4.5f), P(14.5f, 4.5f), P(18, 10), Color, Stroke);
            DL->AddBezierCubic(P(2, 10), P(5.5f, 15.5f), P(14.5f, 15.5f), P(18, 10), Color, Stroke);
            DL->AddCircleFilled(P(10, 10), 2.3f * S, Color);
            break;
        case EEditorIcon::EyeOff:
            DL->AddBezierCubic(P(2, 10), P(5.5f, 4.5f), P(14.5f, 4.5f), P(18, 10), Color, Stroke);
            Line(3.5f, 16.5f, 16.5f, 3.5f);
            break;
        case EEditorIcon::Translate:
            Line(10, 2.5f, 10, 17.5f);
            Line(2.5f, 10, 17.5f, 10);
            Poly({ { 7.5f, 5 }, { 10, 2.5f }, { 12.5f, 5 } });
            Poly({ { 15, 7.5f }, { 17.5f, 10 }, { 15, 12.5f } });
            break;
        case EEditorIcon::Rotate:
            Circle(10, 10, 6.2f);
            Poly({ { 12.8f, 2.2f }, { 15.8f, 5.2f }, { 12.2f, 6.4f } });
            break;
        case EEditorIcon::Scale:
            Box(3.5f, 10.5f, 9.5f, 16.5f);
            Line(9.5f, 10.5f, 16.5f, 3.5f);
            Poly({ { 11.5f, 3.5f }, { 16.5f, 3.5f }, { 16.5f, 8.5f } });
            break;
        case EEditorIcon::Moon:
            DL->PathLineTo(P(8.5f, 2.5f));
            DL->PathBezierCubicCurveTo(P(-1.5f, 6), P(4.5f, 22), P(17, 14.5f));
            DL->PathBezierCubicCurveTo(P(10.5f, 15.5f), P(6.5f, 8.5f), P(8.5f, 2.5f));
            DL->PathStroke(Color, ImDrawFlags_Closed, Stroke);
            break;
        case EEditorIcon::Particle:
            DL->AddCircleFilled(P(6.5f, 12.5f), 2.3f * S, Color);
            DL->AddCircleFilled(P(12.5f, 6.5f), 2.0f * S, Color);
            DL->AddCircleFilled(P(15, 13.5f), 1.6f * S, Color);
            DL->AddCircleFilled(P(6, 5.5f), 1.4f * S, Color);
            break;
        case EEditorIcon::Decal:
            Box(3, 3, 17, 17);
            Circle(10, 10, 3.5f);
            break;
        case EEditorIcon::Bone:
            Line(5.5f, 14.5f, 14.5f, 5.5f);
            Circle(4.5f, 15.5f, 2.2f);
            Circle(15.5f, 4.5f, 2.2f);
            break;
        case EEditorIcon::Leaf:
            DL->PathLineTo(P(4, 16));
            DL->PathBezierCubicCurveTo(P(4, 6), P(10, 3), P(16.5f, 3.5f));
            DL->PathBezierCubicCurveTo(P(17, 10), P(14, 16), P(4, 16));
            DL->PathStroke(Color, ImDrawFlags_Closed, Stroke);
            Line(4, 16, 12.5f, 7.5f);
            break;
        case EEditorIcon::Billboard:
            DL->AddQuadFilled(P(10, 3), P(17, 10), P(10, 17), P(3, 10), Color);
            break;
        case EEditorIcon::Glass:
            Poly({ { 10, 2.5f }, { 17, 10 }, { 10, 17.5f }, { 3, 10 } }, true);
            Line(6.5f, 10, 10, 6.5f);
            break;
        }
    }

    bool DrawLabelEllipsis(ImVec2 LeftCenter, float Width, std::string_view Text, ImU32 Color)
    {
        if (Text.empty() || Width < 1.0f) return !Text.empty();
        const char* Start = Text.data();
        const char* End = Start + Text.size();
        const ImVec2 Sz = ImGui::CalcTextSize(Start, End);
        const ImVec2 P0(LeftCenter.x, LeftCenter.y - Sz.y * 0.5f);
        const ImVec2 P1(P0.x + Width, P0.y + Sz.y);
        ImGui::PushStyleColor(ImGuiCol_Text, ImGui::ColorConvertU32ToFloat4(Color));
        ImGui::RenderTextEllipsis(ImGui::GetWindowDrawList(), P0, P1, P1.x, P1.x, Start, End, &Sz);
        ImGui::PopStyleColor();
        return Sz.x > Width;
    }

    bool SearchBox(const char* Id, char* Buf, size_t Capacity, const char* Hint)
    {
        const auto& S = GetEditorUiStyle();
        const auto& C = S.Colors;
        const bool bClearable = (Buf[0] != '\0');
        const float ClearW = bClearable ? (ImGui::GetFrameHeight() + S.Spacing.Xs) : 0.0f;
        ImGui::SetNextItemWidth(std::max(40.0f, ImGui::GetContentRegionAvail().x - ClearW));
        const ImVec2 Pos = ImGui::GetCursorScreenPos();
        const float H = ImGui::GetFrameHeight();

        ImGui::PushStyleVar(ImGuiStyleVar_FramePadding, ImVec2(H * 0.95f, S.Spacing.FramePadding.y));
        const bool bChanged = ImGui::InputText(Id, Buf, Capacity, ImGuiInputTextFlags_EscapeClearsAll | ImGuiInputTextFlags_AutoSelectAll);
        ImGui::PopStyleVar();

        DrawIcon(EEditorIcon::Search, ImVec2(Pos.x + H * 0.48f, Pos.y + H * 0.5f), ImGui::GetColorU32(C.TextMuted), 13.5f * S.Scale);
        if (Buf[0] == '\0' && !ImGui::IsItemActive())
        {
            const float HintX = Pos.x + H * 0.95f;
            DrawLabelEllipsis(ImVec2(HintX, Pos.y + H * 0.5f), ImGui::GetItemRectMax().x - HintX - 6.0f, Hint, ImGui::GetColorU32(C.TextMuted));
        }

        if (bClearable)
        {
            ImGui::SameLine(0.0f, S.Spacing.Xs);
            ImGui::PushID(Id);
            if (IconButton("##clear", EEditorIcon::Close, "清空搜索"))
            {
                Buf[0] = '\0';
                ImGui::PopID();
                return true;
            }
            ImGui::PopID();
        }
        return bChanged;
    }

    bool IconButton(const char* Id, EEditorIcon Icon, const char* Tooltip, bool bSelected, float Size)
    {
        const auto& S = GetEditorUiStyle();
        const auto& C = S.Colors;
        const float BtnSz = (Size > 0.0f) ? Size : ImGui::GetFrameHeight();
        const ImVec2 Pos = ImGui::GetCursorScreenPos();

        ImGui::PushStyleColor(ImGuiCol_Button, bSelected ? C.AccentActive : ImVec4(0, 0, 0, 0));
        ImGui::PushStyleColor(ImGuiCol_ButtonHovered, bSelected ? C.Accent : C.InputHovered);
        ImGui::PushStyleColor(ImGuiCol_ButtonActive, C.AccentActive);
        ImGui::PushStyleVar(ImGuiStyleVar_FrameBorderSize, bSelected ? 1.0f : 0.0f);
        const bool bPressed = ImGui::Button(Id, ImVec2(BtnSz, BtnSz));
        ImGui::PopStyleVar();
        ImGui::PopStyleColor(3);

        const ImU32 IconCol = ImGui::GetColorU32(bSelected ? ImVec4(1, 1, 1, 1) : (ImGui::IsItemHovered() ? C.Text : C.TextMuted));
        DrawIcon(Icon, ImVec2(Pos.x + BtnSz * 0.5f, Pos.y + BtnSz * 0.5f), IconCol, BtnSz * 0.62f);

        if (Tooltip && ImGui::IsItemHovered(ImGuiHoveredFlags_DelayNormal))
        {
            ImGui::SetTooltip("%s", Tooltip);
        }
        return bPressed;
    }

    bool SegmentButton(const char* Label, bool bSelected, float Width, ImU32 ActiveTint)
    {
        const auto& C = GetEditorUiPalette();
        const ImVec4 ActiveBg = (ActiveTint != 0u) ? ImGui::ColorConvertU32ToFloat4(ActiveTint) : C.AccentActive;
        const ImVec4 ActiveBorder = (ActiveTint != 0u) ? ImVec4(std::min(1.0f, ActiveBg.x * 1.25f), std::min(1.0f, ActiveBg.y * 1.25f), std::min(1.0f, ActiveBg.z * 1.25f), 1.0f) : C.AccentHovered;

        ImGui::PushStyleColor(ImGuiCol_Button, bSelected ? ActiveBg : C.Input);
        ImGui::PushStyleColor(ImGuiCol_ButtonHovered, bSelected ? ActiveBg : C.InputHovered);
        ImGui::PushStyleColor(ImGuiCol_Border, bSelected ? ActiveBorder : C.Border);
        ImGui::PushStyleColor(ImGuiCol_Text, bSelected ? ImVec4(1.0f, 1.0f, 1.0f, 1.0f) : C.TextMuted);
        const bool bPressed = ImGui::Button(Label, ImVec2(Width > 0.0f ? Width : 0.0f, 0.0f));
        ImGui::PopStyleColor(4);
        return bPressed;
    }

    bool SectionHeader(const char* Label, bool bDefaultOpen)
    {
        const auto& S = GetEditorUiStyle();
        const auto& C = S.Colors;
        if (S.Type.Heading) ImGui::PushFont(S.Type.Heading);
        ImGui::PushStyleColor(ImGuiCol_Header, ImVec4(0, 0, 0, 0));
        ImGui::PushStyleColor(ImGuiCol_HeaderHovered, ImVec4(C.SurfaceRaised.x, C.SurfaceRaised.y, C.SurfaceRaised.z, 0.55f));
        ImGui::PushStyleColor(ImGuiCol_HeaderActive, ImVec4(C.InputActive.x, C.InputActive.y, C.InputActive.z, 0.75f));
        ImGui::PushStyleVar(ImGuiStyleVar_FramePadding, ImVec2(2.0f * S.Scale, 5.0f * S.Scale));

        const ImGuiTreeNodeFlags Flags = (bDefaultOpen ? ImGuiTreeNodeFlags_DefaultOpen : 0) | ImGuiTreeNodeFlags_SpanAvailWidth;
        const bool bOpen = ImGui::CollapsingHeader(Label, Flags);
        const ImVec2 RMin = ImGui::GetItemRectMin();
        const ImVec2 RMax = ImGui::GetItemRectMax();
        ImGui::GetWindowDrawList()->AddLine(ImVec2(RMin.x, RMax.y), ImVec2(RMax.x, RMax.y), ImGui::GetColorU32(C.Border), 1.0f);

        ImGui::PopStyleVar();
        ImGui::PopStyleColor(3);
        if (S.Type.Heading) ImGui::PopFont();
        ImGui::Spacing();
        return bOpen;
    }

    bool DragFloat3Axis(const char* Label, float Values[3], float Speed, float MinVal, float MaxVal, const char* Fmt)
    {
        const auto& S = GetEditorUiStyle();
        const auto& C = S.Colors;
        const float Avail = ImGui::GetContentRegionAvail().x;
        const float LabelW = std::clamp(Avail * 0.24f, 52.0f * S.Scale, 82.0f * S.Scale);
        const float Gap = 3.0f * S.Scale;
        const float BadgeW = 14.0f * S.Scale;
        const float TotalCtrlW = std::max(90.0f, Avail - LabelW);
        const float CellW = std::max(30.0f, (TotalCtrlW - Gap * 2.0f) / 3.0f);
        const float InputW = std::max(14.0f, CellW - BadgeW);
        const float H = ImGui::GetFrameHeight();

        static const char* AxisLabels[3] = { "X", "Y", "Z" };
        static const ImU32 AxisColors[3] = {
            UiHexCol32(0xD94848), // Red X
            UiHexCol32(0x2EA043), // Green Y
            UiHexCol32(0x2563EB)  // Blue Z
        };

        bool bChanged = false;
        ImGui::PushID(Label);
        const ImVec2 RowPos = ImGui::GetCursorScreenPos();
        DrawLabelEllipsis(ImVec2(RowPos.x, RowPos.y + H * 0.5f), LabelW - 6.0f, Label, ImGui::GetColorU32(C.TextMuted));
        ImGui::SetCursorScreenPos(ImVec2(RowPos.x + LabelW, RowPos.y));

        ImDrawList* DL = ImGui::GetWindowDrawList();
        const float Rad = 3.0f * S.Scale;
        for (int a = 0; a < 3; ++a)
        {
            if (a > 0) ImGui::SameLine(0.0f, Gap);
            ImGui::PushID(a);

            const ImVec2 BP = ImGui::GetCursorScreenPos();
            DL->AddRectFilled(BP, ImVec2(BP.x + BadgeW, BP.y + H), AxisColors[a], Rad, ImDrawFlags_RoundCornersLeft);
            const ImVec2 TS = ImGui::CalcTextSize(AxisLabels[a]);
            DL->AddText(ImVec2(BP.x + (BadgeW - TS.x) * 0.5f, BP.y + (H - TS.y) * 0.5f), IM_COL32(255, 255, 255, 255), AxisLabels[a]);

            ImGui::Dummy(ImVec2(BadgeW, H));
            ImGui::SameLine(0.0f, 0.0f);
            ImGui::SetNextItemWidth(InputW);
            ImGui::PushStyleVar(ImGuiStyleVar_FrameRounding, Rad);
            if (S.Type.Monospace) ImGui::PushFont(S.Type.Monospace);
            bChanged |= ImGui::DragFloat("##v", &Values[a], Speed, MinVal, MaxVal, Fmt);
            if (S.Type.Monospace) ImGui::PopFont();
            ImGui::PopStyleVar();
            ImGui::PopID();
        }
        ImGui::PopID();
        return bChanged;
    }

    void DrawKpiCard(
        ImDrawList* DL,
        ImVec2 MinP,
        ImVec2 MaxP,
        const char* Title,
        const char* Value,
        const char* Sub,
        ImU32 ValueCol,
        ImU32 BorderCol,
        ImU32 BgCol)
    {
        const auto& S = GetEditorUiStyle();
        const auto& C = S.Colors;
        const float Rad = 6.0f * S.Scale;
        const ImU32 Fill = (BgCol != 0u) ? BgCol : ImGui::GetColorU32(C.Surface);
        const ImU32 Brd  = (BorderCol != 0u) ? BorderCol : ImGui::GetColorU32(C.Border);
        DL->AddRectFilled(MinP, MaxP, Fill, Rad);
        DL->AddRect(MinP, MaxP, Brd, Rad, 0, 1.0f);

        const float PadX = 8.0f * S.Scale;
        const float PadY = 5.0f * S.Scale;
        const float BaseFont = ImGui::GetFontSize();
        DL->PushClipRect(MinP, MaxP, true);
        DL->AddText(nullptr, BaseFont * 0.78f, ImVec2(MinP.x + PadX, MinP.y + PadY), ImGui::GetColorU32(C.TextMuted), Title);
        ImFont* Mono = S.Type.Monospace ? S.Type.Monospace : ImGui::GetFont();
        DL->AddText(Mono, BaseFont * 1.02f, ImVec2(MinP.x + PadX, MinP.y + PadY + BaseFont * 0.96f), ValueCol, Value);
        if (Sub && Sub[0] != '\0')
        {
            DL->AddText(nullptr, BaseFont * 0.72f, ImVec2(MinP.x + PadX, MaxP.y - BaseFont * 1.00f), ImGui::GetColorU32(C.TextMuted), Sub);
        }
        DL->PopClipRect();
    }

    float DrawBadgePill(
        ImDrawList* DL,
        ImVec2 Pos,
        const char* Text,
        ImU32 BgCol,
        ImU32 TextCol,
        ImU32 BorderCol,
        float PadX,
        float PadY)
    {
        const float Scale = GetEditorUiScale();
        const ImVec2 TS = ImGui::CalcTextSize(Text);
        const ImVec2 MaxP(Pos.x + TS.x + PadX * 2.0f * Scale, Pos.y + TS.y + PadY * 2.0f * Scale);
        const float R = (MaxP.y - Pos.y) * 0.5f;
        DL->AddRectFilled(Pos, MaxP, BgCol, R);
        if (BorderCol != 0u)
        {
            DL->AddRect(Pos, MaxP, BorderCol, R, 0, 1.0f);
        }
        DL->AddText(ImVec2(Pos.x + PadX * Scale, Pos.y + PadY * Scale), TextCol, Text);
        return MaxP.x - Pos.x;
    }
}
