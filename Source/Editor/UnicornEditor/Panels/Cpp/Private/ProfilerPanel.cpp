#include "EditorPanelsInternal.h"

// ============================================================================
// SProfilerPanel
// ============================================================================
namespace
{
    ImU32 GetCategoryColor(ESpanCategory Cat, uint8 Alpha = 255)
    {
        switch (Cat)
        {
        case ESpanCategory::InputLogic:          return IM_COL32(0x14, 0xB8, 0xA6, Alpha); // #14B8A6
        case ESpanCategory::SceneSync:           return IM_COL32(0x06, 0xB6, 0xD4, Alpha); // #06B6D4
        case ESpanCategory::EditorUI:            return IM_COL32(0xEC, 0x48, 0x99, Alpha); // #EC4899
        case ESpanCategory::VisibilityCull:      return IM_COL32(0x84, 0xCC, 0x16, Alpha); // #84CC16
        case ESpanCategory::RDGBuildCompile:     return IM_COL32(0x8B, 0x5C, 0xF6, Alpha); // #8B5CF6
        case ESpanCategory::CommandRecordReplay: return IM_COL32(0x3B, 0x82, 0xF6, Alpha); // #3B82F6
        case ESpanCategory::ResourceTransfer:    return IM_COL32(0xF9, 0x73, 0x16, Alpha); // #F97316
        case ESpanCategory::DrawCompute:         return IM_COL32(0x22, 0xC5, 0x5E, Alpha); // #22C55E
        case ESpanCategory::LightingGI:          return IM_COL32(0xF5, 0x9E, 0x0B, Alpha); // #F59E0B
        case ESpanCategory::PostProcess:         return IM_COL32(0xA8, 0x55, 0xF7, Alpha); // #A855F7
        case ESpanCategory::SubmitPresent:       return IM_COL32(0xEA, 0xB3, 0x08, Alpha); // #EAB308
        case ESpanCategory::SyncWait:            return IM_COL32(0xEF, 0x44, 0x44, Alpha); // #EF4444
        default:                                 return IM_COL32(0x64, 0x74, 0x8B, Alpha);
        }
    }

    FString FormatCountCompact(uint64 Value)
    {
        char Buf[32]{};
        if (Value >= 1000000ull)
            std::snprintf(Buf, sizeof(Buf), "%.2fM", static_cast<double>(Value) / 1e6);
        else if (Value >= 1000ull)
            std::snprintf(Buf, sizeof(Buf), "%.1fK", static_cast<double>(Value) / 1e3);
        else
            std::snprintf(Buf, sizeof(Buf), "%llu", static_cast<unsigned long long>(Value));
        return Buf;
    }

    void DrawDashedLineIm(ImDrawList* DL, ImVec2 P0, ImVec2 P1, ImU32 Col, float Thickness = 1.0f, float Dash = 5.0f, float Gap = 4.0f)
    {
        const float Dx = P1.x - P0.x;
        const float Dy = P1.y - P0.y;
        const float Dist = std::sqrt(Dx * Dx + Dy * Dy);
        if (Dist < 1.0f) return;
        const float Ux = Dx / Dist;
        const float Uy = Dy / Dist;
        for (float t = 0.0f; t < Dist; t += Dash + Gap)
        {
            const float tEnd = std::min(t + Dash, Dist);
            DL->AddLine(
                ImVec2(P0.x + Ux * t, P0.y + Uy * t),
                ImVec2(P0.x + Ux * tEnd, P0.y + Uy * tEnd),
                Col, Thickness);
        }
    }

    void DrawHatchedBox(ImDrawList* DL, ImVec2 MinP, ImVec2 MaxP, ImU32 FillCol, ImU32 StripeCol, ImU32 OutlineCol)
    {
        DL->AddRectFilled(MinP, MaxP, FillCol, 2.0f);
        DL->PushClipRect(MinP, MaxP, true);
        const float H = MaxP.y - MinP.y;
        for (float x = MinP.x - H; x < MaxP.x + H; x += 8.0f)
        {
            DL->AddLine(ImVec2(x, MaxP.y), ImVec2(x + H, MinP.y), StripeCol, 1.5f);
        }
        DL->PopClipRect();
        DL->AddRect(MinP, MaxP, OutlineCol, 2.0f, 0, 1.0f);
    }

    const char* FormatFrameTag(uint64 FrameIdx, uint64 /*LatestIdx*/, char* Buf, size_t BufSz)
    {
        std::snprintf(Buf, BufSz, "#%llu", static_cast<unsigned long long>(FrameIdx));
        return Buf;
    }
}

void SProfilerPanel::DrawThreeThreadTimelineTab(const FSceneGeometryStats& SceneStats)
{
    TArray<FFrameTimelineSnapshot> LiveFrames;
    FPipelineSummaryMetrics LiveSummary{};
    if (!bPaused)
    {
        FThreadTimelineProfiler::Get().CaptureRecentFrames(8, LiveFrames, LiveSummary);
        FrozenFrames = LiveFrames;
        FrozenSummary = LiveSummary;
    }
    const TArray<FFrameTimelineSnapshot>& Frames = FrozenFrames;
    const FPipelineSummaryMetrics& Summary = FrozenSummary;

    bool bHasAnyRHI = false;
    for (const auto& F : Frames)
    {
        for (const auto& S : F.Spans)
        {
            if (S.Lane == EThreadLane::RHIThread) { bHasAnyRHI = true; break; }
        }
        if (bHasAnyRHI) break;
    }
    TArray<EThreadLane> VisibleLanes;
    if (bHasAnyRHI)
        VisibleLanes = { EThreadLane::GameThread, EThreadLane::RenderThread, EThreadLane::RHIThread, EThreadLane::GPUQueue };
    else
        VisibleLanes = { EThreadLane::GameThread, EThreadLane::RenderThread, EThreadLane::GPUQueue };
    auto LaneToRow = [&](EThreadLane L) -> int
    {
        for (size_t i = 0; i < VisibleLanes.size(); ++i)
            if (VisibleLanes[i] == L) return static_cast<int>(i);
        return -1;
    };

    // 1. Reference 4 style KPI card rows: Scene Geometry Stats (left) + Pipeline Time-Hiding (right)
    {
        const float Scale = EditorUI::GetEditorUiScale();
        const float AvailW = std::max(400.0f, ImGui::GetContentRegionAvail().x);
        const float CardH = 62.0f * Scale;
        const float Gap = 6.0f * Scale;
        const ImVec2 StartP = ImGui::GetCursorScreenPos();
        ImDrawList* KDL = ImGui::GetWindowDrawList();

        const float LeftW = std::floor(AvailW * 0.36f);
        const float RightW = AvailW - LeftW - 14.0f * Scale;

        const float GCardW = (LeftW - Gap * 2.0f) / 3.0f;
        char TrisSub[48], InstSub[48];
        std::snprintf(TrisSub, sizeof(TrisSub), "可见: %s", FormatCountCompact(SceneStats.VisibleTriangles).c_str());
        if (SceneStats.bHasGpuCullStats && SceneStats.TotalClusters > 0)
        {
            const float CullPct = (static_cast<float>(SceneStats.CulledClusters) / static_cast<float>(SceneStats.TotalClusters)) * 100.0f;
            std::snprintf(InstSub, sizeof(InstSub), "剔除: %.1f%%", CullPct);
        }
        else
        {
            std::snprintf(InstSub, sizeof(InstSub), "Meshlets: %s", FormatCountCompact(SceneStats.VisibleMeshlets).c_str());
        }
        char InstVal[32];
        std::snprintf(InstVal, sizeof(InstVal), "%u/%u", SceneStats.VisibleInstances, SceneStats.TotalInstances);

        EditorUI::DrawKpiCard(KDL, StartP, ImVec2(StartP.x + GCardW, StartP.y + CardH),
            "面片数", FormatCountCompact(SceneStats.TotalTriangles).c_str(), TrisSub, EditorUI::UiHexCol32(0xE8EDF5));
        EditorUI::DrawKpiCard(KDL, ImVec2(StartP.x + GCardW + Gap, StartP.y), ImVec2(StartP.x + GCardW * 2.0f + Gap, StartP.y + CardH),
            "顶点数", FormatCountCompact(SceneStats.TotalVertices).c_str(), FormatCountCompact(SceneStats.UniqueMeshVertices).c_str(), EditorUI::UiHexCol32(0xE8EDF5));
        EditorUI::DrawKpiCard(KDL, ImVec2(StartP.x + (GCardW + Gap) * 2.0f, StartP.y), ImVec2(StartP.x + LeftW, StartP.y + CardH),
            "实例数", InstVal, InstSub, EditorUI::UiHexCol32(0xE8EDF5));

        const float RX = StartP.x + LeftW + 14.0f * Scale;
        const float RCardW = (RightW - Gap * 3.0f) / 4.0f;
        char SerialVal[32], SerialSub[64], FrameVal[32], FrameSub[48], HiddenVal[32], HiddenSub[48], SpeedVal[32];
        std::snprintf(SerialVal, sizeof(SerialVal), "%.1f", Summary.SerialSumMs);
        if (bHasAnyRHI)
            std::snprintf(SerialSub, sizeof(SerialSub), "G%.0f R%.0f H%.0f", Summary.AvgGTMs, Summary.AvgRTMs, Summary.AvgRHIMs);
        else
            std::snprintf(SerialSub, sizeof(SerialSub), "G%.1f R%.1f", Summary.AvgGTMs, Summary.AvgRTMs);
        std::snprintf(FrameVal, sizeof(FrameVal), "%.1f", Summary.ActualFrameMs);
        std::snprintf(FrameSub, sizeof(FrameSub), "%.0f FPS", Summary.ActualFrameMs > 0.01f ? (1000.0f / Summary.ActualFrameMs) : 0.0f);
        std::snprintf(HiddenVal, sizeof(HiddenVal), "-%.1f", Summary.HiddenMs);
        std::snprintf(HiddenSub, sizeof(HiddenSub), "%.0f%%", Summary.HiddenRatioPct);
        std::snprintf(SpeedVal, sizeof(SpeedVal), "%.2fx", Summary.Speedup);
        const char* BottleneckLabel =
            Summary.BottleneckLane == EThreadLane::GameThread   ? "GT Bound" :
            Summary.BottleneckLane == EThreadLane::RenderThread ? "RT Bound" :
            Summary.BottleneckLane == EThreadLane::RHIThread    ? "RHI Bound" : "GPU Bound";

        EditorUI::DrawKpiCard(KDL, ImVec2(RX, StartP.y), ImVec2(RX + RCardW, StartP.y + CardH),
            "串行 (ms)", SerialVal, SerialSub, EditorUI::UiHexCol32(0xE8EDF5));
        EditorUI::DrawKpiCard(KDL, ImVec2(RX + RCardW + Gap, StartP.y), ImVec2(RX + RCardW * 2.0f + Gap, StartP.y + CardH),
            "帧周期 (ms)", FrameVal, FrameSub, EditorUI::UiHexCol32(0xE8EDF5));
        EditorUI::DrawKpiCard(KDL, ImVec2(RX + (RCardW + Gap) * 2.0f, StartP.y), ImVec2(RX + RCardW * 3.0f + Gap * 2.0f, StartP.y + CardH),
            "掩盖 (ms)", HiddenVal, HiddenSub, EditorUI::UiHexCol32(0x34D399), EditorUI::UiHexCol32(0x10B981, 165), EditorUI::UiHexCol32(0x0D1F1B));
        EditorUI::DrawKpiCard(KDL, ImVec2(RX + (RCardW + Gap) * 3.0f, StartP.y), ImVec2(RX + RightW, StartP.y + CardH),
            "加速比", SpeedVal, BottleneckLabel, EditorUI::UiHexCol32(0x38BDF8), EditorUI::UiHexCol32(0x0284C7, 160));

        ImGui::Dummy(ImVec2(AvailW, CardH + 4.0f * Scale));
    }

    ImGui::Separator();

    // Compute a compact 3-frame wall-clock concurrent window [T0Us, TMaxUs] anchored on the
    // latest completed frame while drawing ALL overlapping frames (including concurrent GT/RT).
    size_t LastCompleteIdx = Frames.empty() ? 0 : (Frames.size() - 1);
    for (size_t i = Frames.size(); i > 0; --i)
    {
        bool bDone = false;
        for (const auto& S : Frames[i - 1].Spans)
        {
            if (bHasAnyRHI ? (S.Lane == EThreadLane::RHIThread && S.Depth == 0)
                           : (S.Lane == EThreadLane::RenderThread && S.Depth == 0))
            {
                bDone = true;
                break;
            }
        }
        if (bDone)
        {
            LastCompleteIdx = i - 1;
            break;
        }
    }

    uint64 LatestFrameIdx = Frames.empty() ? 0 : Frames[LastCompleteIdx].FrameIndex;
    uint64 AnchorEndUs = 0;
    if (!Frames.empty())
    {
        const FFrameTimelineSnapshot& AnchorF = Frames[LastCompleteIdx];
        for (const auto& S : AnchorF.Spans)
        {
            if (S.Lane == EThreadLane::RHIThread || S.Lane == EThreadLane::GPUQueue)
            {
                if (S.EndUs > AnchorEndUs) AnchorEndUs = S.EndUs;
            }
        }
        if (AnchorEndUs == 0)
        {
            for (const auto& S : AnchorF.Spans)
                if (S.EndUs > AnchorEndUs) AnchorEndUs = S.EndUs;
        }
    }
    const double TargetThreeFrameMs = (Summary.ActualFrameMs > 0.2f)
        ? static_cast<double>(Summary.ActualFrameMs) * 3.0
        : 10.0;
    const uint64 ThreeFrameUs = static_cast<uint64>(std::max(1000.0, TargetThreeFrameMs * 1000.0));
    const uint64 TMaxUs = AnchorEndUs;
    const uint64 T0Us = (TMaxUs > ThreeFrameUs) ? (TMaxUs - ThreeFrameUs) : 0;
    const double WindowSpanMs = std::max(1.0, static_cast<double>(TMaxUs - T0Us) * 0.001);

    // 2. Toolbar
    if (ImGui::SmallButton(bPaused ? "[>] 恢复录制" : "[||] 暂停"))
        bPaused = !bPaused;
    ImGui::SameLine();
    ImGui::TextDisabled("时间窗: %.2f ms (三帧跨度)", WindowSpanMs);
    ImGui::SameLine();
    ImGui::Checkbox("交接连线", &bShowHandoffArrows);
    ImGui::SameLine();
    ImGui::Checkbox("帧边框", &bShowFrameBorders);
    ImGui::SameLine();
    ImGui::TextColored(ImVec4(0.13f, 0.83f, 0.93f, 1.0f), "  |  Ctrl+悬停查看详情并锁定同帧链路");

    // 3. Substage color legend (auto-wraps cleanly)
    ImDrawList* DL = ImGui::GetWindowDrawList();
    for (uint8 i = 0; i < static_cast<uint8>(ESpanCategory::Count); ++i)
    {
        const auto Cat = static_cast<ESpanCategory>(i);
        const ImVec2 P = ImGui::GetCursorScreenPos();
        if (Cat == ESpanCategory::SyncWait)
            DrawHatchedBox(DL, ImVec2(P.x, P.y + 3.0f), ImVec2(P.x + 11.0f, P.y + 14.0f),
                IM_COL32(239, 68, 68, 70), IM_COL32(239, 68, 68, 220), IM_COL32(239, 68, 68, 255));
        else
            DL->AddRectFilled(ImVec2(P.x, P.y + 3.0f), ImVec2(P.x + 11.0f, P.y + 14.0f), GetCategoryColor(Cat), 2.0f);
        ImGui::Dummy(ImVec2(14.0f, 16.0f));
        ImGui::SameLine(0.0f, 2.0f);
        ImGui::TextUnformatted(FThreadTimelineProfiler::GetCategoryName(Cat));
        if (i + 1 < static_cast<uint8>(ESpanCategory::Count))
        {
            const float NextRight = ImGui::GetItemRectMax().x + 95.0f;
            const float WinRight = ImGui::GetWindowPos().x + ImGui::GetWindowContentRegionMax().x;
            if (NextRight < WinRight)
                ImGui::SameLine(0.0f, 10.0f);
        }
    }

    // 4. 4-Lane Gantt Canvas (reserve room below for per-stage duration breakdown strip)
    const ImVec2 Avail = ImGui::GetContentRegionAvail();
    constexpr float BreakdownStripH = 74.0f;
    const float CanvasH = std::max(165.0f, Avail.y - BreakdownStripH - 6.0f);
    const float CanvasW = std::max(400.0f, Avail.x);
    const ImVec2 CanvasPos = ImGui::GetCursorScreenPos();
    const ImVec2 CanvasEnd(CanvasPos.x + CanvasW, CanvasPos.y + CanvasH);
    ImGui::InvisibleButton("##TimelineCanvas", ImVec2(CanvasW, CanvasH));

    DL->AddRectFilled(CanvasPos, CanvasEnd, EditorUI::UiHexCol32(0x0E1117), 5.0f);
    DL->AddRect(CanvasPos, CanvasEnd, EditorUI::UiHexCol32(0x262D3D), 5.0f, 0, 1.0f);

    if (Frames.empty())
    {
        DL->AddText(ImVec2(CanvasPos.x + 20.0f, CanvasPos.y + CanvasH * 0.45f),
            IM_COL32(138, 144, 160, 255), "正在采集三线程流水线数据...");
        return;
    }

    constexpr float LeftLabelW = 148.0f;
    constexpr float RulerH = 24.0f;
    const float PlotX0 = CanvasPos.x + LeftLabelW;
    const float PlotX1 = CanvasEnd.x - 10.0f;
    const float PlotW = std::max(100.0f, PlotX1 - PlotX0);
    const float LaneAreaY0 = CanvasPos.y + RulerH + 2.0f;
    const float LaneH = (CanvasEnd.y - LaneAreaY0 - 4.0f) / static_cast<float>(std::max<size_t>(1, VisibleLanes.size()));

    auto MsToX = [&](double Ms) -> float
    {
        return PlotX0 + static_cast<float>(Ms / WindowSpanMs) * PlotW;
    };

    // Ruler with dynamic tick spacing (~6-10 ticks across WindowSpanMs)
    DL->AddLine(ImVec2(CanvasPos.x, CanvasPos.y + RulerH), ImVec2(CanvasEnd.x, CanvasPos.y + RulerH), IM_COL32(50, 54, 64, 255));
    DL->AddLine(ImVec2(PlotX0, CanvasPos.y), ImVec2(PlotX0, CanvasEnd.y), IM_COL32(50, 54, 64, 255));
    DL->AddText(ImVec2(CanvasPos.x + 10.0f, CanvasPos.y + 4.0f), IM_COL32(138, 144, 160, 255), "线程 / 队列泳道");

    const double TickSteps[] = { 0.5, 1.0, 2.0, 4.0, 5.0, 10.0, 20.0, 50.0 };
    double StepMs = 2.0;
    for (double Cand : TickSteps)
    {
        if (WindowSpanMs / Cand <= 10.0)
        {
            StepMs = Cand;
            break;
        }
    }
    for (double m = 0.0; m <= WindowSpanMs + 1e-6; m += StepMs)
    {
        const float X = MsToX(m);
        if (X > PlotX1) break;
        DL->AddLine(ImVec2(X, CanvasPos.y + RulerH), ImVec2(X, CanvasEnd.y), IM_COL32(42, 46, 56, 255));
        char Buf[16]{};
        if (StepMs < 1.0) std::snprintf(Buf, sizeof(Buf), "%.1fms", m);
        else std::snprintf(Buf, sizeof(Buf), "%.0fms", m);
        DL->AddText(ImVec2(X + 3.0f, CanvasPos.y + 4.0f), IM_COL32(138, 144, 160, 255), Buf);
    }

    // Budget dashed lines (8.33ms & 16.67ms)
    if (8.33 <= WindowSpanMs)
    {
        const float Bx = MsToX(8.33);
        DrawDashedLineIm(DL, ImVec2(Bx, CanvasPos.y + RulerH), ImVec2(Bx, CanvasEnd.y), IM_COL32(34, 197, 94, 175), 1.5f);
        DL->AddText(ImVec2(Bx + 4.0f, CanvasEnd.y - 16.0f), IM_COL32(34, 197, 94, 210), "8.33ms (120Hz)");
    }
    if (16.67 <= WindowSpanMs)
    {
        const float Bx = MsToX(16.67);
        DrawDashedLineIm(DL, ImVec2(Bx, CanvasPos.y + RulerH), ImVec2(Bx, CanvasEnd.y), IM_COL32(245, 158, 11, 175), 1.5f);
        DL->AddText(ImVec2(Bx + 4.0f, CanvasEnd.y - 16.0f), IM_COL32(245, 158, 11, 210), "16.67ms (60Hz)");
    }

    // Lane dividers & labels
    for (size_t Li = 0; Li < VisibleLanes.size(); ++Li)
    {
        const float Ly = LaneAreaY0 + static_cast<float>(Li) * LaneH;
        if (Li > 0)
            DL->AddLine(ImVec2(CanvasPos.x, Ly), ImVec2(CanvasEnd.x, Ly), IM_COL32(40, 44, 53, 255));
        DL->AddText(ImVec2(CanvasPos.x + 10.0f, Ly + LaneH * 0.5f - 8.0f),
            IM_COL32(216, 220, 228, 255), FThreadTimelineProfiler::GetLaneName(VisibleLanes[Li]));
    }

    // Detect hovered substage before drawing so Ctrl+Hover can highlight matching frame across all lanes
    const ImVec2 MousePos = ImGui::GetMousePos();
    const bool bCtrlDown = ImGui::GetIO().KeyCtrl;
    const FThreadSpanEvent* HoveredSpan = nullptr;
    uint64 HoveredFrameIdx = UINT64_MAX;
    double HoveredThreadTotalMs = 0.0;

    auto GetBarRect = [&](const FThreadSpanEvent& Ev, ImVec2& OutMin, ImVec2& OutMax) -> bool
    {
        if (Ev.EndUs < T0Us || Ev.StartUs > TMaxUs) return false;
        const double SMs = (Ev.StartUs >= T0Us) ? static_cast<double>(Ev.StartUs - T0Us) * 0.001 : -static_cast<double>(T0Us - Ev.StartUs) * 0.001;
        const double EMs = (Ev.EndUs >= T0Us) ? static_cast<double>(Ev.EndUs - T0Us) * 0.001 : -static_cast<double>(T0Us - Ev.EndUs) * 0.001;
        if (EMs < 0.0 || SMs > WindowSpanMs) return false;
        const float X0 = std::max(PlotX0, MsToX(SMs));
        const float X1 = std::min(PlotX1, std::max(X0 + 2.0f, MsToX(EMs)));
        const int L = LaneToRow(Ev.Lane);
        if (L < 0) return false;
        const float Ly = LaneAreaY0 + static_cast<float>(L) * LaneH;
        const float BarH = std::max(16.0f, LaneH - 18.0f);
        const float Y0 = Ly + (LaneH - BarH) * 0.5f + 4.0f;
        OutMin = ImVec2(X0, Y0);
        OutMax = ImVec2(X1, Y0 + BarH);
        return true;
    };

    // Hit-test Depth==1 spans
    for (const auto& F : Frames)
    {
        for (const auto& S : F.Spans)
        {
            if (S.Depth != 1) continue;
            ImVec2 Mn, Mx;
            if (!GetBarRect(S, Mn, Mx)) continue;
            if (MousePos.x >= Mn.x && MousePos.x <= Mx.x && MousePos.y >= Mn.y && MousePos.y <= Mx.y)
            {
                HoveredSpan = &S;
                HoveredFrameIdx = F.FrameIndex;
            }
        }
    }

    if (HoveredSpan)
    {
        for (const auto& F : Frames)
        {
            if (F.FrameIndex != HoveredFrameIdx) continue;
            for (const auto& S : F.Spans)
            {
                if (S.Lane == HoveredSpan->Lane && S.Depth == 0)
                    HoveredThreadTotalMs = S.GetDurationMs();
            }
            if (HoveredThreadTotalMs <= 0.001)
            {
                for (const auto& S : F.Spans)
                    if (S.Lane == HoveredSpan->Lane && S.Depth == 1 && S.Category != ESpanCategory::SyncWait)
                        HoveredThreadTotalMs += S.GetDurationMs();
            }
        }
    }

    const bool bLockHighlight = bCtrlDown && (HoveredSpan != nullptr);

    // Draw 3-frame parallel overlap highlight band (where GT, RT, RHI active intervals all overlap)
    struct FInterval { double S, E; };
    auto CollectLaneIntervals = [&](EThreadLane Lane) -> TArray<FInterval>
    {
        TArray<FInterval> Out;
        for (const auto& F : Frames)
        {
            for (const auto& S : F.Spans)
            {
                if (S.Lane == Lane && S.Depth == 0 && S.EndUs > S.StartUs)
                {
                    Out.push_back({ static_cast<double>(S.StartUs - T0Us) * 0.001,
                                    static_cast<double>(S.EndUs - T0Us) * 0.001 });
                }
            }
        }
        return Out;
    };
    // Draw parallel overlap highlight band (GT ∩ RT, or GT ∩ RT ∩ RHI when 3-thread is active)
    const auto GTInts = CollectLaneIntervals(EThreadLane::GameThread);
    const auto RTInts = CollectLaneIntervals(EThreadLane::RenderThread);
    const auto RHIInts = bHasAnyRHI ? CollectLaneIntervals(EThreadLane::RHIThread) : TArray<FInterval>{};
    for (const auto& g : GTInts)
    {
        for (const auto& r : RTInts)
        {
            const double OS = std::max(g.S, r.S);
            const double OE = std::min(g.E, r.E);
            if (OE <= OS) continue;
            if (!bHasAnyRHI)
            {
                const float BX0 = std::max(PlotX0, MsToX(OS));
                const float BX1 = std::min(PlotX1, MsToX(OE));
                if (BX1 > BX0 + 2.0f)
                {
                    DL->AddRectFilled(ImVec2(BX0, LaneAreaY0), ImVec2(BX1, CanvasEnd.y - 1.0f),
                        IM_COL32(34, 211, 238, 28));
                }
            }
            else
            {
                for (const auto& h : RHIInts)
                {
                    const double OS3 = std::max(OS, h.S);
                    const double OE3 = std::min(OE, h.E);
                    if (OE3 <= OS3) continue;
                    const float BX0 = std::max(PlotX0, MsToX(OS3));
                    const float BX1 = std::min(PlotX1, MsToX(OE3));
                    if (BX1 > BX0 + 2.0f)
                    {
                        DL->AddRectFilled(ImVec2(BX0, LaneAreaY0), ImVec2(BX1, CanvasEnd.y - 1.0f),
                            IM_COL32(34, 211, 238, 28));
                    }
                }
            }
        }
    }

    // Track outer frame anchors for handoff arrows
    struct FAnchor { bool bValid = false; ImVec2 MinP, MaxP; };
    TArray<std::array<FAnchor, 4>> FrameAnchors(Frames.size());

    // Draw substage segments (Depth==1) clipped to plot area
    DL->PushClipRect(ImVec2(PlotX0, LaneAreaY0), ImVec2(PlotX1, CanvasEnd.y), true);
    for (size_t Fi = 0; Fi < Frames.size(); ++Fi)
    {
        const auto& F = Frames[Fi];
        const bool bDim = bLockHighlight && (F.FrameIndex != HoveredFrameIdx);
        const uint8 Alpha = bDim ? 85 : 235;

        for (const auto& S : F.Spans)
        {
            if (S.Depth != 1) continue;
            ImVec2 Mn, Mx;
            if (!GetBarRect(S, Mn, Mx)) continue;

            if (S.Category == ESpanCategory::SyncWait)
            {
                DrawHatchedBox(DL, Mn, Mx,
                    IM_COL32(239, 68, 68, bDim ? 25 : 65),
                    IM_COL32(239, 68, 68, bDim ? 70 : 195),
                    IM_COL32(239, 68, 68, bDim ? 80 : 210));
            }
            else
            {
                DL->AddRectFilled(Mn, Mx, GetCategoryColor(S.Category, Alpha));
                DL->AddLine(ImVec2(Mx.x, Mn.y), ImVec2(Mx.x, Mx.y), IM_COL32(20, 22, 26, 200));
            }

            if (HoveredSpan == &S)
            {
                DL->AddRect(Mn, Mx, IM_COL32(255, 255, 255, 255), 1.0f, 0, 2.0f);
            }

            const ImVec2 TxtSz = ImGui::CalcTextSize(S.Name);
            if ((Mx.x - Mn.x) >= TxtSz.x + 8.0f)
            {
                DL->AddText(
                    ImVec2(Mn.x + ((Mx.x - Mn.x) - TxtSz.x) * 0.5f, Mn.y + ((Mx.y - Mn.y) - TxtSz.y) * 0.5f),
                    bDim ? IM_COL32(203, 213, 225, 130) : IM_COL32(255, 255, 255, 245),
                    S.Name);
            }
        }

        // Outer frame borders & tags (Depth==0)
        for (const auto& S : F.Spans)
        {
            if (S.Depth != 0) continue;
            ImVec2 Mn, Mx;
            if (!GetBarRect(S, Mn, Mx)) continue;
            FrameAnchors[Fi][static_cast<size_t>(S.Lane)] = { true, Mn, Mx };

            if (bShowFrameBorders)
            {
                const ImU32 BrdCol = (bLockHighlight && F.FrameIndex == HoveredFrameIdx)
                    ? IM_COL32(34, 211, 238, 255)
                    : (bDim ? IM_COL32(148, 163, 184, 80) : IM_COL32(255, 255, 255, 210));
                DL->AddRect(Mn, Mx, BrdCol, 3.0f, 0, (bLockHighlight && F.FrameIndex == HoveredFrameIdx) ? 2.0f : 1.0f);
            }

            char TagBuf[16]{};
            char Label[64]{};
            std::snprintf(Label, sizeof(Label), "帧 %s (%.2fms)",
                FormatFrameTag(F.FrameIndex, LatestFrameIdx, TagBuf, sizeof(TagBuf)), S.GetDurationMs());
            DL->AddText(ImVec2(Mn.x + 2.0f, Mn.y - 14.0f),
                bDim ? IM_COL32(148, 163, 184, 120) : IM_COL32(226, 232, 240, 245), Label);
        }
    }

    // Handoff arrows along visible lanes (GT -> RT -> [RHI ->] GPU) for each frame
    if (bShowHandoffArrows)
    {
        for (size_t Fi = 0; Fi < Frames.size(); ++Fi)
        {
            const bool bHi = bLockHighlight && (Frames[Fi].FrameIndex == HoveredFrameIdx);
            const bool bDim = bLockHighlight && !bHi;
            const ImU32 ACol = bHi ? IM_COL32(34, 211, 238, 245) : (bDim ? IM_COL32(148, 163, 184, 55) : IM_COL32(148, 163, 184, 165));
            for (size_t Li = 0; Li + 1 < VisibleLanes.size(); ++Li)
            {
                const auto& Src = FrameAnchors[Fi][static_cast<size_t>(VisibleLanes[Li])];
                const auto& Dst = FrameAnchors[Fi][static_cast<size_t>(VisibleLanes[Li + 1])];
                if (!Src.bValid || !Dst.bValid) continue;
                DrawDashedLineIm(DL, ImVec2(Src.MaxP.x - 2.0f, Src.MaxP.y), ImVec2(Dst.MinP.x + 2.0f, Dst.MinP.y), ACol, bHi ? 2.0f : 1.0f);
            }
        }
    }
    DL->PopClipRect();

    // Hover Tooltip: normal = single line; Ctrl+Hover = rich detail popup
    if (HoveredSpan)
    {
        char TagBuf[16]{};
        const char* FTag = FormatFrameTag(HoveredFrameIdx, LatestFrameIdx, TagBuf, sizeof(TagBuf));
        const double DurMs = HoveredSpan->GetDurationMs();

        if (!bCtrlDown)
        {
            ImGui::BeginTooltip();
            ImGui::Text("%s: %.3f ms  (按住 Ctrl 查看详情)", HoveredSpan->Name, DurMs);
            ImGui::EndTooltip();
        }
        else
        {
            const double StartMs = (HoveredSpan->StartUs >= T0Us) ? static_cast<double>(HoveredSpan->StartUs - T0Us) * 0.001 : 0.0;
            const double EndMs = (HoveredSpan->EndUs >= T0Us) ? static_cast<double>(HoveredSpan->EndUs - T0Us) * 0.001 : 0.0;
            const double Pct = (HoveredThreadTotalMs > 0.001) ? (DurMs / HoveredThreadTotalMs) * 100.0 : 0.0;

            ImGui::BeginTooltip();
            ImGui::TextColored(ImGui::ColorConvertU32ToFloat4(GetCategoryColor(HoveredSpan->Category)),
                "帧 %s · %s · %s   %.3f ms",
                FTag, FThreadTimelineProfiler::GetLaneName(HoveredSpan->Lane), HoveredSpan->Name, DurMs);
            ImGui::Separator();
            ImGui::TextDisabled("类别: %s  |  开始 %.2f ms -> 结束 %.2f ms  (占本线程 %.1f%%)",
                FThreadTimelineProfiler::GetCategoryName(HoveredSpan->Category), StartMs, EndMs, Pct);

            if (HoveredSpan->PayloadType == ESpanPayloadType::Transfer)
            {
                const auto& T = HoveredSpan->Payload.Transfer;
                ImGui::Text("拷贝次数: %u  |  总字节: %.2f MB", T.CopyCount, static_cast<double>(T.Bytes) / (1024.0 * 1024.0));
                ImGui::Text("纹理数: %u  |  缓冲数: %u  |  Barrier: %u", T.TextureCount, T.BufferCount, T.BarrierCount);
            }
            else if (HoveredSpan->PayloadType == ESpanPayloadType::Draw)
            {
                const auto& D = HoveredSpan->Payload.Draw;
                ImGui::Text("DrawCalls: %u  |  Dispatches: %u  |  PSO 切换: %u", D.DrawCalls, D.Dispatches, D.PsoSwitches);
                ImGui::Text("提交三角形数: %s", FormatCountCompact(D.Triangles).c_str());
            }
            else if (HoveredSpan->PayloadType == ESpanPayloadType::RDG)
            {
                const auto& R = HoveredSpan->Payload.RDG;
                ImGui::Text("活跃 Pass: %u  |  裁剪 Pass: %u  |  Barrier: %u", R.ActivePasses, R.CulledPasses, R.BarrierCount);
                ImGui::Text("显存别名节省: %.2f MB", static_cast<double>(R.AliasedSavedBytes) / (1024.0 * 1024.0));
            }
            ImGui::TextColored(ImVec4(0.13f, 0.83f, 0.93f, 1.0f), "[Ctrl+悬停] 已锁定详情 · 同帧 %s 链路高亮中", FTag);
            ImGui::EndTooltip();
        }
    }

    // 5. Compact per-stage duration breakdown strip for the latest RHI-completed frame (N)
    if (!Frames.empty())
    {
        const FFrameTimelineSnapshot& LastF = Frames[LastCompleteIdx];
        ImGui::Separator();
        for (EThreadLane Lane : VisibleLanes)
        {
            ImGui::TextDisabled("%-12s:", FThreadTimelineProfiler::GetLaneName(Lane));
            bool bAny = false;
            for (const auto& S : LastF.Spans)
            {
                if (S.Lane != Lane || S.Depth != 1) continue;
                ImGui::SameLine(0.0f, 8.0f);
                const ImVec2 P = ImGui::GetCursorScreenPos();
                DL->AddRectFilled(ImVec2(P.x, P.y + 4.0f), ImVec2(P.x + 8.0f, P.y + 12.0f), GetCategoryColor(S.Category), 2.0f);
                ImGui::Dummy(ImVec2(10.0f, 14.0f));
                ImGui::SameLine(0.0f, 2.0f);
                ImGui::Text("%s %.2fms", S.Name, S.GetDurationMs());
                bAny = true;
            }
            if (!bAny)
            {
                ImGui::SameLine(0.0f, 8.0f);
                ImGui::TextDisabled("(无采样)");
            }
        }
    }
}

void SProfilerPanel::Draw(
    const TArray<FStageRuntimeStats>& Stats,
    const FSceneGeometryStats& SceneStats,
    uint32 ActivePasses,
    uint32 CulledPasses,
    uint64 PeakTransientBytes,
    uint64 ValidationErrors,
    bool bFocusTimelineTab,
    uint64 AliasedSavedBytes,
    uint64 GPUSceneBytes)
{
    const FString Title = LOCTEXT("Panel_Profiler", "内存与 GPU 剖析器").ToString() + "###ProfilerPanel";
    if (!ImGui::Begin(Title.c_str()))
    {
        ImGui::End();
        return;
    }

    if (ImGui::BeginTabBar("##ProfilerTabs"))
    {
        const ImGuiTabItemFlags TimelineFlags = bFocusTimelineTab ? ImGuiTabItemFlags_SetSelected : ImGuiTabItemFlags_None;
        if (ImGui::BeginTabItem("双线程流水线", nullptr, TimelineFlags))
        {
            DrawThreeThreadTimelineTab(SceneStats);
            ImGui::EndTabItem();
        }

        if (ImGui::BeginTabItem("GPU Pass 与显存"))
        {
            ImGui::Text("%s: %u   |   %s: %u   |   %s: ",
                LOCTEXT("Profiler_ActivePasses", "活跃 RDG Pass").ToString().c_str(), ActivePasses,
                LOCTEXT("Profiler_CulledPasses", "裁剪 Pass").ToString().c_str(), CulledPasses,
                LOCTEXT("Profiler_Validation", "Vulkan 验证错误").ToString().c_str());
            ImGui::SameLine();
            ImGui::TextColored(ValidationErrors == 0 ? ImVec4(0.35f, 0.92f, 0.55f, 1.0f) : ImVec4(1.0f, 0.35f, 0.35f, 1.0f),
                "%llu", static_cast<unsigned long long>(ValidationErrors));

            const float RealGpuFrameMs = GDynamicRHI ? GDynamicRHI->GetLastFrameGpuTotalMs() : 0.0f;
            float SumPassMs = 0.0f;
            uint64 SumStagePersistentBytes = 0;
            for (const auto& S : Stats)
            {
                if (!S.bIsNull)
                {
                    SumPassMs += S.GpuTimeMs;
                    SumStagePersistentBytes += S.Footprint.GpuPersistentBytes;
                }
            }
            ImGui::TextDisabled("真实 GPU 帧总跨度 (FrameBegin~End): %.2f ms   |   各阶段跨度累计 (含并行重叠): %.2f ms",
                RealGpuFrameMs, SumPassMs);

            // Real VRAM breakdown (VK_EXT_memory_budget + VMA + tracked live objects)
            FRHIMemoryStats MemStats{};
            if (GDynamicRHI && GDynamicRHI->GetMemoryStats(MemStats))
            {
                constexpr double ToMB = 1.0 / (1024.0 * 1024.0);
                constexpr double ToGB = 1.0 / (1024.0 * 1024.0 * 1024.0);
                const double UsageGB = static_cast<double>(MemStats.DeviceLocalUsageBytes) * ToGB;
                const double TotalGB = std::max(0.01, static_cast<double>(MemStats.DeviceLocalTotalBytes) * ToGB);
                const double BudgetGB = static_cast<double>(MemStats.DeviceLocalBudgetBytes) * ToGB;
                const float Frac = static_cast<float>(std::clamp(UsageGB / TotalGB, 0.0, 1.0));
                const uint64 ExternalBytes = (MemStats.DeviceLocalUsageBytes > MemStats.VmaDeviceBlockBytes)
                    ? (MemStats.DeviceLocalUsageBytes - MemStats.VmaDeviceBlockBytes)
                    : 0ull;

                ImGui::Spacing();
                char BarOverlay[128]{};
                std::snprintf(BarOverlay, sizeof(BarOverlay), "进程专用显存: %.2f / %.2f GB (可用预算 %.2f GB)%s",
                    UsageGB, TotalGB, BudgetGB,
                    MemStats.bHasMemoryBudgetExt ? "" : " [无 VK_EXT_memory_budget]");
                const ImVec4 BarCol = (Frac > 0.85f) ? ImVec4(0.92f, 0.30f, 0.28f, 1.0f)
                                    : (Frac > 0.65f) ? ImVec4(0.92f, 0.68f, 0.22f, 1.0f)
                                                     : ImVec4(0.22f, 0.66f, 0.90f, 1.0f);
                ImGui::PushStyleColor(ImGuiCol_PlotHistogram, BarCol);
                ImGui::ProgressBar(Frac, ImVec2(-1.0f, ImGui::GetFrameHeight()), BarOverlay);
                ImGui::PopStyleColor();

                ImGui::Text("VMA 物理块: %.1f MB (对象 %.1f MB)  |  贴图: %.1f MB  |  缓冲: %.1f MB (含光追 AS: %.1f MB)  |  RDG 别名堆: %.1f MB",
                    static_cast<double>(MemStats.VmaDeviceBlockBytes) * ToMB,
                    static_cast<double>(MemStats.VmaDeviceAllocBytes) * ToMB,
                    static_cast<double>(MemStats.LiveTextureBytes) * ToMB,
                    static_cast<double>(MemStats.LiveBufferBytes) * ToMB,
                    static_cast<double>(MemStats.LiveASBytes) * ToMB,
                    static_cast<double>(MemStats.LiveAliasedHeapBytes) * ToMB);
                ImGui::Text("驱动 / NGX (DLSS·DLRR) / Swapchain: %.1f MB  |  共享系统内存: %.1f MB  |  GPUScene: %.1f MB",
                    static_cast<double>(ExternalBytes) * ToMB,
                    static_cast<double>(MemStats.HostVisibleUsageBytes) * ToMB,
                    static_cast<double>(GPUSceneBytes) * ToMB);
                ImGui::Text("RDG 瞬态显存峰值: %.2f MB  |  RDG 显存别名节省: %.2f MB  |  各阶段持久化小计: %.2f MB",
                    static_cast<double>(PeakTransientBytes) * ToMB,
                    static_cast<double>(AliasedSavedBytes) * ToMB,
                    static_cast<double>(SumStagePersistentBytes) * ToMB);
                ImGui::TextDisabled("注：进程专用显存含 VMA、NGX DLSS/DLRR 模型、Swapchain 与驱动；任务管理器总计另含 DWM 与其他进程。");
            }
            else
            {
                ImGui::Text("%s: %.2f MB  |  RDG 显存别名节省: %.2f MB  |  各阶段持久化小计: %.2f MB",
                    LOCTEXT("Profiler_PeakTransient", "瞬态显存峰值").ToString().c_str(),
                    static_cast<double>(PeakTransientBytes) / (1024.0 * 1024.0),
                    static_cast<double>(AliasedSavedBytes) / (1024.0 * 1024.0),
                    static_cast<double>(SumStagePersistentBytes) / (1024.0 * 1024.0));
            }
            ImGui::Separator();
            if (ImGui::BeginTable("##ProfilerTable", 4, ImGuiTableFlags_BordersInnerH | ImGuiTableFlags_RowBg | ImGuiTableFlags_Resizable))
            {
                ImGui::TableSetupColumn(LOCTEXT("Profiler_Stage", "阶段").ToString().c_str(), ImGuiTableColumnFlags_WidthStretch, 0.30f);
                ImGui::TableSetupColumn("耗时占比", ImGuiTableColumnFlags_WidthStretch, 0.34f);
                ImGui::TableSetupColumn(LOCTEXT("Profiler_Time", "耗时 (ms)").ToString().c_str(), ImGuiTableColumnFlags_WidthFixed, 92.0f);
                ImGui::TableSetupColumn(LOCTEXT("Profiler_VRAM", "持久化显存").ToString().c_str(), ImGuiTableColumnFlags_WidthFixed, 96.0f);
                ImGui::TableHeadersRow();

                float MaxStageMs = 0.1f;
                for (const auto& S : Stats) { if (!S.bIsNull) MaxStageMs = std::max(MaxStageMs, S.GpuTimeMs); }
                ImDrawList* TDL = ImGui::GetWindowDrawList();

                for (const auto& S : Stats)
                {
                    const bool bExpandable = !S.SubPassTimings.empty() &&
                                             (S.SubPassTimings.size() > 1 || S.StageId == "Shadow");
                    ImGui::TableNextRow();
                    ImGui::TableSetColumnIndex(0);
                    bool bOpen = false;
                    if (bExpandable)
                    {
                        ImGuiTreeNodeFlags Flags = ImGuiTreeNodeFlags_SpanFullWidth;
                        if (S.StageId == "Shadow") Flags |= ImGuiTreeNodeFlags_DefaultOpen;
                        bOpen = ImGui::TreeNodeEx(S.StageId.c_str(), Flags);
                    }
                    else
                    {
                        ImGui::TextUnformatted(S.StageId.c_str());
                    }
                    ImGui::TableSetColumnIndex(1);
                    if (S.bIsNull)
                    {
                        ImGui::TextDisabled("%s", S.ImplTypeName.c_str());
                    }
                    else
                    {
                        const ImVec2 BP = ImGui::GetCursorScreenPos();
                        const float BW = std::max(24.0f, ImGui::GetContentRegionAvail().x - 6.0f);
                        const float BH = 10.0f;
                        const float Frac = std::clamp(S.GpuTimeMs / MaxStageMs, 0.02f, 1.0f);
                        TDL->AddRectFilled(ImVec2(BP.x, BP.y + 3.0f), ImVec2(BP.x + BW, BP.y + 3.0f + BH), EditorUI::UiHexCol32(0x1D222E), 3.0f);
                        TDL->AddRectFilled(ImVec2(BP.x, BP.y + 3.0f), ImVec2(BP.x + BW * Frac, BP.y + 3.0f + BH), EditorUI::UiStageColor(S.StageId, false), 3.0f);
                        ImGui::Dummy(ImVec2(BW, BH + 6.0f));
                    }
                    ImGui::TableSetColumnIndex(2);
                    ImGui::Text("%.3f ms", S.GpuTimeMs);
                    ImGui::TableSetColumnIndex(3);
                    ImGui::Text("%.2f MB", static_cast<double>(S.Footprint.GpuPersistentBytes) / (1024.0 * 1024.0));

                    if (bOpen)
                    {
                        for (const auto& Sub : S.SubPassTimings)
                        {
                            const float Pct = (S.GpuTimeMs > 1e-4f) ? (Sub.GpuTimeMs / S.GpuTimeMs * 100.0f) : 0.0f;
                            ImGui::TableNextRow();
                            ImGui::TableSetColumnIndex(0);
                            ImGui::TextDisabled("  %s", Sub.PassName.c_str());
                            ImGui::TableSetColumnIndex(1);
                            ImGui::TextDisabled("子 Pass (%.1f%%)", Pct);
                            ImGui::TableSetColumnIndex(2);
                            ImGui::Text("%.3f ms", Sub.GpuTimeMs);
                            ImGui::TableSetColumnIndex(3);
                            ImGui::TextDisabled("-");
                        }
                        ImGui::TreePop();
                    }
                }
                ImGui::EndTable();
            }
            ImGui::EndTabItem();
        }
        ImGui::EndTabBar();
    }
    ImGui::End();
}

