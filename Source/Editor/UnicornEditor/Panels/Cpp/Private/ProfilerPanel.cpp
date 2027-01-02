#include "EditorPanelsInternal.h"
#include "BufferStructInspector.h"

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

void SProfilerPanel::CommitFrozenSnapshot(FProfilerFrozenSnapshot Snapshot)
{
    FrozenSnapshot = std::move(Snapshot);
    FrozenFrames = FrozenSnapshot.TimelineFrames;
    FrozenSummary = FrozenSnapshot.TimelineSummary;
    bHasFrozenSnapshot = true;
    bPaused = true;
}

namespace
{
    const char* FormatBytesCompact(uint64 Bytes, char* Buf, size_t BufSz)
    {
        if (Bytes == 0)
        {
            std::snprintf(Buf, BufSz, "-");
            return Buf;
        }
        const double MB = static_cast<double>(Bytes) / (1024.0 * 1024.0);
        if (MB >= 0.01)
            std::snprintf(Buf, BufSz, "%.2f MB", MB);
        else
            std::snprintf(Buf, BufSz, "%.1f KB", static_cast<double>(Bytes) / 1024.0);
        return Buf;
    }

    const char* GetExecKindLabel(ERDGPassExecKind Kind)
    {
        switch (Kind)
        {
        case ERDGPassExecKind::Raster:           return "Rasterize";
        case ERDGPassExecKind::Compute:          return "Compute";
        case ERDGPassExecKind::RasterAndCompute: return "R+C";
        case ERDGPassExecKind::Transfer:         return "Transfer";
        case ERDGPassExecKind::Native:           return "Native";
        default:                                 return "No-Op";
        }
    }

    ImU32 GetExecKindColor(ERDGPassExecKind Kind)
    {
        switch (Kind)
        {
        case ERDGPassExecKind::Raster:           return IM_COL32(0x3B, 0x82, 0xF6, 255);
        case ERDGPassExecKind::Compute:          return IM_COL32(0x10, 0xB9, 0x81, 255);
        case ERDGPassExecKind::RasterAndCompute: return IM_COL32(0xA8, 0x55, 0xF7, 255);
        case ERDGPassExecKind::Transfer:         return IM_COL32(0xF5, 0x9E, 0x0B, 255);
        case ERDGPassExecKind::Native:           return IM_COL32(0xEC, 0x48, 0x99, 255);
        default:                                 return IM_COL32(0x64, 0x74, 0x8B, 255);
        }
    }

    const char* GetPixelFormatShort(EPixelFormat Fmt)
    {
        switch (Fmt)
        {
        case EPixelFormat::R8_UNORM:            return "R8";
        case EPixelFormat::R8G8B8A8_UNORM:      return "RGBA8";
        case EPixelFormat::R8G8B8A8_SRGB:       return "RGBA8_sRGB";
        case EPixelFormat::B8G8R8A8_UNORM:      return "BGRA8";
        case EPixelFormat::B8G8R8A8_SRGB:       return "BGRA8_sRGB";
        case EPixelFormat::R16G16_SFLOAT:       return "RG16F";
        case EPixelFormat::R32G32_SFLOAT:       return "RG32F";
        case EPixelFormat::R16G16B16A16_UNORM:  return "RGBA16";
        case EPixelFormat::R16G16B16A16_SFLOAT: return "RGBA16F";
        case EPixelFormat::R32G32B32A32_SFLOAT: return "RGBA32F";
        case EPixelFormat::R32_SFLOAT:          return "R32F";
        case EPixelFormat::R32_UINT:            return "R32U";
        case EPixelFormat::D32_SFLOAT:          return "D32F";
        case EPixelFormat::D24_UNORM_S8_UINT:   return "D24S8";
        default:                                return "Unknown";
        }
    }

    FString DescribePassActionChinese(const FString& PassName, ERDGPassExecKind /*Kind*/)
    {
        auto Has = [&](const char* Sub) { return PassName.find(Sub) != FString::npos; };
        if (Has("Shadow_ParallelCull"))          return "全部阴影视图并行视锥剔除";
        if (Has("Shadow_CSM_Clear"))             return "CSM 阴影图集深度清除";
        if (Has("Shadow_CSM_Cascade") && Has("_Cull"))   return "级联阴影计算剔除";
        if (Has("Shadow_CSM_Cascade") && Has("_Raster")) return "级联阴影深度光栅化";
        if (Has("Shadow_CSM_Cascade"))           return "级联阴影深度生成";
        if (Has("Shadow_PointLight") && Has("_Cull"))    return "点光源阴影面计算剔除";
        if (Has("Shadow_PointLight") && Has("_Raster"))  return "点光源阴影面深度光栅化";
        if (Has("Shadow_PointLight"))            return "点光源阴影面深度生成";
        if (Has("Skeletal_AssetSkinning"))       return "骨骼蒙皮计算变形";
        if (Has("Skeletal_RestUpload"))          return "静止姿态骨骼顶点上传";
        if (Has("Skeletal_GBufferDraw"))         return "骨骼模型 GBuffer 光栅化";
        if (Has("GPUDriven_InstanceCull"))     return "实例剔除生成候选层级节点";
        if (Has("GPUDriven_HierarchyCull"))    return "层级 BVH 遍历生成候选簇";
        if (Has("GPUDriven_Phase1_ClusterCull")) return "Phase1 候选簇 LOD 选择与剔除";
        if (Has("GPUDriven_Phase2_ClusterCull")) return "Phase2 遮挡重测候选簇剔除";
        if (Has("GPUDriven_Phase1_Cull"))      return "Phase1 簇视锥剔除";
        if (Has("GPUDriven_Phase1_Raster"))      return "Phase1 主几何光栅化";
        if (Has("GPUDriven_Phase2_Cull"))        return "Phase2 遮挡重测剔除";
        if (Has("GPUDriven_Phase2_Disocclusion")) return "Phase2 补画光栅化";
        if (Has("BuildHiZ_Phase1"))              return "Phase1 构建 Hi-Z 深度金字塔";
        if (Has("BuildHiZ_Final"))               return "构建最终 Hi-Z 深度金字塔";
        if (Has("RebuildHiZ_PostDynamic"))       return "动态物体后重建 Hi-Z";
        if (Has("VisibilityResolve"))            return "可见性缓冲解析至 GBuffer";
        if (Has("BuildMeshArgs"))                return "生成间接绘制参数";
        if (Has("ResetCompactArgs"))             return "重置压缩参数";
        if (Has("Compact"))                      return "压缩可见三角形索引";
        if (Has("Readback"))                     return "统计数据回读拷贝";
        if (Has("DeferredDecalPass"))            return "延迟贴花投影";
        if (Has("Clustered_BuildAABB"))          return "构建集群光照包围盒";
        if (Has("Clustered_LightCull"))          return "集群光源求交剔除";
        if (Has("Clustered_DeferredLighting"))   return "集群延迟直接光照";
        if (Has("StandardDeferredLighting"))     return "标准延迟直接光照";
        if (Has("DDGI_RayTrace"))                return "DDGI 探针光线追踪";
        if (Has("DDGI_UpdateIrradiance"))        return "DDGI 更新辐照度图集";
        if (Has("DDGI_UpdateVisibility"))        return "DDGI 更新可见性图集";
        if (Has("DDGI_Evaluate"))                return "DDGI 采样评估漫反射间接光";
        if (Has("ReSTIRGI_InitialSample"))       return "ReSTIR GI 初始采样";
        if (Has("ReSTIRGI_TemporalReuse"))       return "ReSTIR GI 时域复用";
        if (Has("ReSTIRGI_SpatialReuse"))        return "ReSTIR GI 空域复用";
        if (Has("ReSTIRGI_Resolve"))             return "ReSTIR GI 解析输出";
        if (Has("SSGI_RayMarch"))                return "屏幕空间 GI 光线步进";
        if (Has("SVGF_Temporal"))                return "SVGF 时域累积与方差估计";
        if (Has("SVGF_"))                        return "SVGF 小波空间降噪";
        if (Has("ReLAX_Temporal"))               return "ReLAX 时域累积";
        if (Has("ReLAX_"))                       return "ReLAX 空间降噪";
        if (Has("Bilateral_"))                   return "双边滤波降噪";
        if (Has("IBL_IntegrateBRDFLUT"))         return "预计算 BRDF LUT";
        if (Has("IBL_GenerateSkyMip0"))          return "生成天空环境贴图 Mip0";
        if (Has("IBL_PrefilterSkyGGX"))          return "预滤波 GGX 天空反射";
        if (Has("SpecularReflectionPass"))       return "镜面反射追踪/计算";
        if (Has("SpecularReSTIRSpatialPass"))    return "镜面 ReSTIR 空间复用";
        if (Has("SpecReflTemporalPass"))         return "镜面反射时域稳帧";
        if (Has("LightingCompositePass"))        return "光照合成 (直接+间接+反射)";
        if (Has("SkyAndCloudPass"))              return "天空大气与体积云渲染";
        if (Has("TranslucencyPass"))             return "半透明前向排序绘制";
        if (Has("Particle_Simulate"))            return "粒子模拟更新";
        if (Has("Particle_RenderBillboards"))    return "粒子公告板绘制";
        if (Has("Billboard_Render"))             return "独立公告板绘制";
        if (Has("TAA_Resolve"))                  return "TAA 时域抗锯齿解析";
        if (Has("TAA_RCAS"))                     return "TAA 锐化 (RCAS)";
        if (Has("NVIDIA_DLSS_SR_Evaluate"))      return "DLSS-SR 超分重建";
        if (Has("NVIDIA_DLRR_UnifiedEvaluate"))  return "DLRR 统一重建降噪";
        if (Has("DLRR_GuidePack"))               return "DLRR 引导缓冲打包";
        if (Has("DoF_GatherBokeh"))              return "物理景深 CoC 散景汇聚";
        if (Has("AutoExposure_ClearHistogram"))  return "自动曝光直方图清零";
        if (Has("AutoExposure_BuildHistogram"))  return "自动曝光 256 桶直方图统计";
        if (Has("AutoExposure_Adapt"))           return "自动曝光分位数时域适应";
        if (Has("AutoExposure_Readback"))        return "自动曝光异步读回";
        if (Has("SPDBloom_Downsample4Mips"))     return "SPD 单遍 4 级泛光提取下采样";
        if (Has("SPDBloom_Upsample_"))           return "SPD 泛光 Tent 上采样";
        if (Has("Bloom_Extract"))                return "泛光高光提取";
        if (Has("Bloom_"))                       return "泛光多级降/升采样";
        if (Has("ToneMappingPass"))              return "色调映射与输出";
        if (Has("PinInspectPass"))               return "引脚探针可视化";
        if (Has("EditorImGuiComposite"))         return "编辑器 ImGui 界面合成";
        if (Has("EditorImGuiCapture"))           return "编辑器界面截图捕获";
        if (Has("GPUScene_DynamicSync"))         return "GPUScene 动态变换同步";
        return PassName;
    }

    ERDGPassExecKind GetSubOpExecKind(ERHISubOpKind Kind)
    {
        switch (Kind)
        {
        case ERHISubOpKind::Dispatch:
        case ERHISubOpKind::DispatchIndirect:
            return ERDGPassExecKind::Compute;
        case ERHISubOpKind::CopyBuffer:
        case ERHISubOpKind::FillBuffer:
        case ERHISubOpKind::UpdateBuffer:
            return ERDGPassExecKind::Transfer;
        default:
            return ERDGPassExecKind::Raster;
        }
    }

    FString DescribeSubOpActionChinese(const FRHISubOpRecord& Op)
    {
        auto Has = [](const FString& S, const char* Sub) { return S.find(Sub) != FString::npos; };
        switch (Op.Kind)
        {
        case ERHISubOpKind::UpdateBuffer: return FString("上传/更新缓冲 ") + Op.ResourceHint;
        case ERHISubOpKind::FillBuffer:   return FString("清零/填充缓冲 ") + Op.ResourceHint;
        case ERHISubOpKind::CopyBuffer:   return FString("拷贝缓冲 ") + Op.ResourceHint;
        default: break;
        }
        const FString& P = Op.PipelineName;
        if (Has(P, "InstanceCull"))        return "实例视锥剔除并输出根节点";
        if (Has(P, "HierarchyCull"))       return "BVH 节点层级遍历剔除";
        if (Has(P, "BuildDispatchArgs"))   return "生成间接派发参数";
        if (Has(P, "Phase1ClusterCull"))   return "候选簇 LOD 选择与视锥背面剔除";
        if (Has(P, "Phase1Cull"))          return "Phase1 簇视锥与背面剔除";
        if (Has(P, "Phase2Cull"))          return "Phase2 Hi-Z 遮挡重测剔除";
        if (Has(P, "CullBlockScan") || Has(P, "LocalScan")) return "可见性标志块内前缀和扫描";
        if (Has(P, "CullGlobalScan") || Has(P, "BlockSum")) return "全局块和前缀扫描";
        if (Has(P, "CullScatter") || Has(P, "Scatter"))     return "回写压缩后的可见绘制参数";
        if (Has(P, "HiZ"))                 return "Hi-Z 深度金字塔降采样";
        if (Has(P, "VisBuffer") && Has(P, "Masked")) return "Alpha 裁切几何可见性光栅化";
        if (Has(P, "VisBuffer"))           return "不透明几何可见性光栅化";
        if (Has(P, "Shadow") && Has(P, "Cull"))      return "阴影视图视锥剔除";
        if (Has(P, "BuildTaskArgs"))       return "生成 Mesh Shader 间接任务参数";
        if (Has(P, "Shadow") && Has(P, "Opaque"))    return "不透明几何阴影深度光栅化";
        if (Has(P, "Shadow"))              return "Alpha 裁切几何阴影深度光栅化";
        return P.empty() ? FString("GPU 子操作") : P;
    }

    void ResolveSubOpResources(
        const FRHISubOpRecord& Op,
        const FSubPassGpuTiming& ParentSub,
        TArray<FRDGPassResourceRef>& OutInputs,
        TArray<FRDGPassResourceRef>& OutOutputs)
    {
        auto FindBySub = [](const TArray<FRDGPassResourceRef>& List, const char* Sub, TArray<FRDGPassResourceRef>& Dest)
        {
            for (const auto& R : List)
            {
                if (R.Name.find(Sub) != FString::npos) Dest.push_back(R);
            }
        };
        auto Has = [](const FString& S, const char* Sub) { return S.find(Sub) != FString::npos; };

        if (Op.Kind == ERHISubOpKind::UpdateBuffer || Op.Kind == ERHISubOpKind::FillBuffer)
        {
            FRDGPassResourceRef Ref;
            Ref.Name = Op.ResourceHint.empty() ? FString("Buffer") : Op.ResourceHint;
            Ref.bIsTexture = false;
            Ref.bIsTransient = false;
            Ref.SizeBytes = Op.Param0;
            if (!Op.InlineData.empty())
            {
                Ref.SnapshotKey = "Inline_" + std::to_string(ParentSub.ExecutionOrderIndex) + "_" + Ref.Name;
            }
            OutOutputs.push_back(std::move(Ref));
            return;
        }
        if (Op.Kind == ERHISubOpKind::CopyBuffer)
        {
            OutInputs = ParentSub.Inputs;
            OutOutputs = ParentSub.Outputs;
            return;
        }

        const FString& P = Op.PipelineName;
        if (Has(P, "Phase1Cull") || Has(P, "Phase2Cull"))
        {
            OutInputs = ParentSub.Inputs;
            FindBySub(ParentSub.Outputs, "CullFlags", OutOutputs);
            if (OutOutputs.empty()) OutOutputs = ParentSub.Outputs;
            return;
        }
        if (Has(P, "CullBlockScan") || Has(P, "LocalScan"))
        {
            FindBySub(ParentSub.Outputs, "CullFlags", OutInputs);
            FindBySub(ParentSub.Outputs, "CullLocalPrefix", OutOutputs);
            FindBySub(ParentSub.Outputs, "CullBlockSums", OutOutputs);
            if (OutInputs.empty()) OutInputs = ParentSub.Inputs;
            if (OutOutputs.empty()) OutOutputs = ParentSub.Outputs;
            return;
        }
        if (Has(P, "CullGlobalScan") || Has(P, "BlockSum"))
        {
            FindBySub(ParentSub.Outputs, "CullBlockSums", OutInputs);
            FindBySub(ParentSub.Outputs, "CullBlockSums", OutOutputs);
            if (OutInputs.empty()) OutInputs = ParentSub.Inputs;
            if (OutOutputs.empty()) OutOutputs = ParentSub.Outputs;
            return;
        }
        if (Has(P, "CullScatter") || Has(P, "Scatter"))
        {
            FindBySub(ParentSub.Outputs, "CullFlags", OutInputs);
            FindBySub(ParentSub.Outputs, "CullLocalPrefix", OutInputs);
            FindBySub(ParentSub.Outputs, "CullBlockSums", OutInputs);
            FindBySub(ParentSub.Outputs, "DrawArgs", OutOutputs);
            FindBySub(ParentSub.Outputs, "DrawCount", OutOutputs);
            if (OutInputs.empty()) OutInputs = ParentSub.Inputs;
            if (OutOutputs.empty()) OutOutputs = ParentSub.Outputs;
            return;
        }
        OutInputs = ParentSub.Inputs;
        OutOutputs = ParentSub.Outputs;
    }

    struct FTexPresetOption
    {
        const char* Label;
        uint32 InspectMode;
        uint32 ChannelMask;
    };

    TArray<FTexPresetOption> BuildTexturePresets(const FRDGPassResourceRef& Res)
    {
        const FString& N = Res.Name;
        if (Res.Format == EPixelFormat::R32_UINT || N.find("VisibilityBuffer") != FString::npos)
        {
            return {
                { "哈希综合 (VisID)", 12u, 0xFu },
                { "可见簇ID (ClusterID)", 19u, 0xFu },
                { "局部三角ID (PrimID)", 20u, 0xFu }
            };
        }
        if (N.find("AlbedoMetallic") != FString::npos)
        {
            return {
                { "Albedo (RGB 基础色)", 1u, 0xFu },
                { "Metallic (A 金属度)", 2u, 0xFu },
                { "原始 RGBA", 0u, 0xFu }
            };
        }
        if (N.find("NormalRoughness") != FString::npos)
        {
            return {
                { "世界法线 (解码 Oct)", 3u, 0xFu },
                { "粗糙度 (B)", 4u, 0xFu },
                { "清漆 (A)", 13u, 0xFu },
                { "原始八面体法线 (RG)", 18u, 0xFu }
            };
        }
        if (N.find("EmissiveAO") != FString::npos)
        {
            return {
                { "自发光 (RGB ACES)", 14u, 0xFu },
                { "环境遮蔽 AO (A)", 10u, 0xFu },
                { "原始 RGBA", 0u, 0xFu }
            };
        }
        if (Res.Format == EPixelFormat::D32_SFLOAT || Res.Format == EPixelFormat::D24_UNORM_S8_UINT)
        {
            if (N.find("Shadow") != FString::npos)
            {
                return {
                    { "阴影图集深度", 7u, 0xFu },
                    { "线性灰度 (R)", 11u, 0xFu }
                };
            }
            return {
                { "线性深度 (Reverse-Z)", 5u, 0xFu },
                { "原始深度 (R)", 11u, 0xFu }
            };
        }
        if (N.find("HiZ") != FString::npos)
        {
            return {
                { "Hi-Z 深度可视化", 6u, 0xFu },
                { "原始深度 (R)", 11u, 0xFu }
            };
        }
        if (N.find("MotionVector") != FString::npos || Res.Format == EPixelFormat::R16G16_SFLOAT)
        {
            return {
                { "运动向量 (幅度)", 9u, 0xFu },
                { "水平位移 (dU)", 16u, 0xFu },
                { "垂直位移 (dV)", 17u, 0xFu },
                { "原始 RG", 0u, 0xFu }
            };
        }
        if (Res.Format == EPixelFormat::R16G16B16A16_SFLOAT || Res.Format == EPixelFormat::R32G32B32A32_SFLOAT)
        {
            return {
                { "HDR ACES 色调映射", 8u, 0xFu },
                { "亮度 (Luminance)", 15u, 0xFu },
                { "原始线性 RGB", 0u, 0xFu },
                { "Alpha (A 置信度)", 11u, 0x8u }
            };
        }
        if (Res.Format == EPixelFormat::R32_SFLOAT || Res.Format == EPixelFormat::R8_UNORM)
        {
            return {
                { "灰度 (R)", 11u, 0xFu },
                { "原始 RGBA", 0u, 0xFu }
            };
        }
        return {
            { "原始 RGB", 0u, 0xFu },
            { "亮度 (Luminance)", 15u, 0xFu }
        };
    }

    void DecodeOctNormalCPU(float X, float Y, float& OutX, float& OutY, float& OutZ)
    {
        float FX = X * 2.0f - 1.0f;
        float FY = Y * 2.0f - 1.0f;
        float FZ = 1.0f - std::abs(FX) - std::abs(FY);
        if (FZ < 0.0f)
        {
            const float OX = FX;
            FX = (1.0f - std::abs(FY)) * (OX >= 0.0f ? 1.0f : -1.0f);
            FY = (1.0f - std::abs(OX)) * (FY >= 0.0f ? 1.0f : -1.0f);
        }
        const float Len = std::sqrt(FX * FX + FY * FY + FZ * FZ);
        if (Len > 1e-6f)
        {
            OutX = FX / Len; OutY = FY / Len; OutZ = FZ / Len;
        }
        else
        {
            OutX = 0.0f; OutY = 0.0f; OutZ = 1.0f;
        }
    }

    void DrawResourceCard(
        const FRDGPassResourceRef& Res,
        const std::function<void*(const FString&)>& LookupPreviewTex,
        const std::function<bool(const FString&, FBufferSnapshotData&)>& LookupBufferData,
        const TMap<FString, FBufferSnapshotData>* FrozenBuffers,
        TMap<FString, bool>& InOutBufExpanded,
        TMap<FString, int>& InOutBufStart,
        TMap<FString, int>& InOutBufCount,
        TArray<FBufferInspectRequest>& OutRequestedBuffers,
        float Scale,
        bool bPaused,
        bool bTimingAndVramOnly,
        const FBufferSnapshotData* InlineOverrideData = nullptr,
        const std::function<void(const FRDGPassResourceRef&)>& OnDoubleClickTex = nullptr)
    {
        const FString StableId = !Res.SnapshotKey.empty() ? Res.SnapshotKey : Res.Name;
        ImGui::PushID(StableId.c_str());
        char SizeBuf[32]{};
        FormatBytesCompact(Res.SizeBytes, SizeBuf, sizeof(SizeBuf));
        const char* LifeTag = Res.bIsAliased ? "别名瞬态" : (Res.bIsTransient ? "瞬态" : "持久化");

        if (!Res.bIsTexture)
        {
            ImGui::TextColored(ImVec4(0.95f, 0.75f, 0.30f, 1.0f), "[Buffer]");
            ImGui::SameLine();
            ImGui::Text("%s  |  %s  |  %s", Res.Name.c_str(), SizeBuf, LifeTag);

            if (!bTimingAndVramOnly && !Res.SnapshotKey.empty())
            {
                bool& bExp = InOutBufExpanded[Res.SnapshotKey];
                int& StartIdx = InOutBufStart[Res.SnapshotKey];
                int& MaxCount = InOutBufCount[Res.SnapshotKey];
                if (MaxCount <= 0) MaxCount = 10;
                const char* CurLabel = bExp ? "查看结构化内容" : "不查看";
                ImGui::SameLine();
                ImGui::SetNextItemWidth(110.0f * Scale);
                if (ImGui::BeginCombo("##BufOpt", CurLabel))
                {
                    if (ImGui::Selectable("不查看", !bExp)) bExp = false;
                    if (ImGui::Selectable("查看结构化内容", bExp)) bExp = true;
                    ImGui::EndCombo();
                }

                if (bExp)
                {
                    const uint64 Stride = BufferInspector::EstimateStructStride(Res.Name);
                    OutRequestedBuffers.push_back({ Res.SnapshotKey, static_cast<uint64>(std::max(0, StartIdx)) * Stride });
                    FBufferSnapshotData Data;
                    bool bFound = false;
                    if (InlineOverrideData && !InlineOverrideData->Bytes.empty())
                    {
                        Data = *InlineOverrideData;
                        bFound = true;
                    }
                    else if (bPaused && FrozenBuffers)
                    {
                        auto It = FrozenBuffers->find(Res.SnapshotKey);
                        if (It != FrozenBuffers->end())
                        {
                            Data = It->second;
                            bFound = true;
                        }
                    }
                    else if (LookupBufferData)
                    {
                        bFound = LookupBufferData(Res.SnapshotKey, Data);
                    }
                    if (bFound)
                    {
                        BufferInspector::DrawStructuredBufferView(Res.Name, Data, StartIdx, MaxCount);
                    }
                    else
                    {
                        ImGui::TextDisabled(bPaused ? "  [当前冻结帧未捕获该 Buffer]" : "  [等待 GPU Buffer 回读...]");
                    }
                }
            }
            ImGui::PopID();
            return;
        }

        ImGui::Text("%s", Res.Name.c_str());
        ImGui::SameLine();
        ImGui::TextDisabled("%s %ux%u | %s | %s",
            GetPixelFormatShort(Res.Format), Res.Width, Res.Height, SizeBuf, LifeTag);

        void* TexId = (LookupPreviewTex && !Res.SnapshotKey.empty()) ? LookupPreviewTex(Res.SnapshotKey) : nullptr;
        if (TexId)
        {
            const float Aspect = (Res.Height > 0) ? (static_cast<float>(Res.Width) / static_cast<float>(Res.Height)) : (16.0f / 9.0f);
            const float MaxW = 192.0f * Scale;
            const float MaxH = 108.0f * Scale;
            float DrawW = MaxW;
            float DrawH = DrawW / std::max(0.25f, Aspect);
            if (DrawH > MaxH)
            {
                DrawH = MaxH;
                DrawW = DrawH * Aspect;
            }
            ImGui::Image(reinterpret_cast<ImTextureID>(TexId), ImVec2(DrawW, DrawH));
            if (ImGui::IsItemHovered())
            {
                if (ImGui::IsMouseClicked(ImGuiMouseButton_Left) && OnDoubleClickTex)
                {
                    OnDoubleClickTex(Res);
                }
                const float ZoomMaxW = 512.0f * Scale;
                const float ZoomMaxH = 288.0f * Scale;
                float ZW = ZoomMaxW;
                float ZH = ZW / std::max(0.25f, Aspect);
                if (ZH > ZoomMaxH)
                {
                    ZH = ZoomMaxH;
                    ZW = ZH * Aspect;
                }
                ImGui::BeginTooltip();
                ImGui::Text("%s  (%s %ux%u Mips:%u)", Res.Name.c_str(), GetPixelFormatShort(Res.Format), Res.Width, Res.Height, Res.MipLevels);
                ImGui::TextDisabled("大小: %s  |  生命周期: %s  |  左键点击全屏检视（支持缩放、像素查看与通道切换）", SizeBuf, LifeTag);
                ImGui::Image(reinterpret_cast<ImTextureID>(TexId), ImVec2(ZW, ZH));
                ImGui::EndTooltip();
            }
        }
        else if (bTimingAndVramOnly)
        {
            // No readback mode: metadata already displayed above.
        }
        else if (Res.Depth > 1)
        {
            ImGui::TextDisabled("  [3D 纹理 (%ux%ux%u) 暂不预览]", Res.Width, Res.Height, Res.Depth);
        }
        else
        {
            ImGui::TextDisabled(bPaused ? "  [当前冻结帧未捕获该纹理]" : "  [等待 GPU 回读捕获...]");
        }
        ImGui::PopID();
    }
}

FProfilerDrawResult SProfilerPanel::Draw(
    bool* pOpen,
    const TArray<FStageRuntimeStats>& LiveStats,
    const FSceneGeometryStats& LiveSceneStats,
    uint32 LiveActivePasses,
    uint32 LiveCulledPasses,
    uint64 LivePeakTransientBytes,
    uint64 LiveValidationErrors,
    bool bFocusTimelineTab,
    uint64 LiveAliasedSavedBytes,
    uint64 LiveGPUSceneBytes,
    std::function<void*(const FString& SnapshotKey)> LookupPreviewTex,
    std::function<bool(const FString& SnapshotKey, FBufferSnapshotData& OutData)> LookupBufferData,
    std::function<void*(const FTextureInspectRequest& Req)> LookupInspectTex,
    std::function<bool(const FString& SnapshotKey, FTexturePixelSnapshot& OutPixels)> LookupTexturePixels)
{
    FProfilerDrawResult Result;
    const float Scale = EditorUI::GetEditorUiScale();

    auto OpenTextureViewer = [this](const FRDGPassResourceRef& Res)
    {
        bTextureViewerOpen = true;
        ViewerSnapshotKey = Res.SnapshotKey;
        ViewerRes = Res;
        const auto Presets = BuildTexturePresets(Res);
        ViewerInspectMode = Presets.empty() ? 0u : Presets[0].InspectMode;
        ViewerChannelMask = Presets.empty() ? 0xFu : Presets[0].ChannelMask;
        ViewerZoom = 1.0f;
        ViewerPanX = 0.0f;
        ViewerPanY = 0.0f;
        bViewerFitOnce = true;
    };

    if (bMaximized)
    {
        const ImGuiViewport* VP = ImGui::GetMainViewport();
        ImGui::SetNextWindowPos(VP->WorkPos, ImGuiCond_Always);
        ImGui::SetNextWindowSize(VP->WorkSize, ImGuiCond_Always);
    }
    else if (bRestoreWindowBounds)
    {
        ImGui::SetNextWindowPos(ImVec2(SavedWinX, SavedWinY), ImGuiCond_Always);
        ImGui::SetNextWindowSize(ImVec2(SavedWinW, SavedWinH), ImGuiCond_Always);
        bRestoreWindowBounds = false;
    }
    else
    {
        ImGui::SetNextWindowSize(ImVec2(1080.0f * Scale, 720.0f * Scale), ImGuiCond_FirstUseEver);
    }
    const FString Title = LOCTEXT("Panel_Profiler_Dev", "开发者模式 · 内存与 GPU 剖析器").ToString() + "###ProfilerPanel";
    if (!ImGui::Begin(Title.c_str(), pOpen, ImGuiWindowFlags_NoDocking))
    {
        ImGui::End();
        return Result;
    }

    // Unified Pause/Freeze & Fullscreen Toolbar across both tabs
    if (ImGui::Button(bMaximized ? "还原窗口" : "全屏"))
    {
        if (!bMaximized)
        {
            const ImVec2 Pos = ImGui::GetWindowPos();
            const ImVec2 Sz = ImGui::GetWindowSize();
            SavedWinX = Pos.x; SavedWinY = Pos.y;
            SavedWinW = Sz.x;  SavedWinH = Sz.y;
            bMaximized = true;
        }
        else
        {
            bMaximized = false;
            bRestoreWindowBounds = true;
        }
    }
    ImGui::SameLine();
    if (!bPaused)
    {
        if (ImGui::Button("[||] 暂停抓取 (冻结单帧)"))
        {
            bPaused = true;
            Result.bRequestFreezeCapture = true;
        }
        ImGui::SameLine();
        ImGui::TextColored(ImVec4(0.20f, 0.85f, 0.55f, 1.0f), "● 实时采集中");
    }
    else
    {
        if (ImGui::Button("[>] 恢复实时抓取"))
        {
            bPaused = false;
            bHasFrozenSnapshot = false;
            Result.bRequestResume = true;
        }
        ImGui::SameLine();
        if (ImGui::Button("[◎] 抓取下一帧"))
        {
            Result.bRequestFreezeCapture = true;
        }
        ImGui::SameLine();
        if (bHasFrozenSnapshot)
        {
            ImGui::TextColored(ImVec4(0.96f, 0.62f, 0.04f, 1.0f),
                "■ 已冻结单帧 #%llu — 所有数据与纹理已锁定",
                static_cast<unsigned long long>(FrozenSnapshot.FrameIndex));
        }
        else
        {
            ImGui::TextColored(ImVec4(0.96f, 0.62f, 0.04f, 1.0f), "■ 正在冻结单帧...");
        }
    }
    ImGui::SameLine();
    if (ImGui::Checkbox("不回读资源 (仅看耗时与显存)", &bTimingAndVramOnly))
    {
        if (bTimingAndVramOnly)
        {
            Result.bRequestClearSnapshots = true;
        }
    }
    ImGui::SameLine();
    ImGui::TextDisabled("  |  按 Tab 开关开发者模式");
    ImGui::Separator();

    const bool bUseFrozen = bPaused && bHasFrozenSnapshot;
    const TArray<FStageRuntimeStats>& Stats = bUseFrozen ? FrozenSnapshot.StageStats : LiveStats;
    const FSceneGeometryStats& SceneStats = bUseFrozen ? FrozenSnapshot.SceneStats : LiveSceneStats;
    const uint32 ActivePasses = bUseFrozen ? FrozenSnapshot.ActivePasses : LiveActivePasses;
    const uint32 CulledPasses = bUseFrozen ? FrozenSnapshot.CulledPasses : LiveCulledPasses;
    const uint64 PeakTransientBytes = bUseFrozen ? FrozenSnapshot.PeakTransientBytes : LivePeakTransientBytes;
    const uint64 AliasedSavedBytes = bUseFrozen ? FrozenSnapshot.AliasedSavedBytes : LiveAliasedSavedBytes;
    const uint64 GPUSceneBytes = bUseFrozen ? FrozenSnapshot.GPUSceneBytes : LiveGPUSceneBytes;
    const uint64 ValidationErrors = bUseFrozen ? FrozenSnapshot.ValidationErrors : LiveValidationErrors;
    const float RealGpuFrameMs = bUseFrozen
        ? FrozenSnapshot.RealGpuFrameMs
        : (GDynamicRHI ? GDynamicRHI->GetLastFrameGpuTotalMs() : 0.0f);

    ActiveExpandedPassKeys.clear();
    ActiveRequestedBuffers.clear();

    if (ImGui::BeginTabBar("##ProfilerTabs"))
    {
        const ImGuiTabItemFlags TimelineFlags = bFocusTimelineTab ? ImGuiTabItemFlags_SetSelected : ImGuiTabItemFlags_None;
        if (ImGui::BeginTabItem("双线程流水线", nullptr, TimelineFlags))
        {
            DrawThreeThreadTimelineTab(SceneStats);
            ImGui::EndTabItem();
        }

        const ImGuiTabItemFlags GpuTabFlags = (!bFocusTimelineTab && !bDefaultGpuTabApplied)
            ? ImGuiTabItemFlags_SetSelected : ImGuiTabItemFlags_None;
        if (!bFocusTimelineTab) bDefaultGpuTabApplied = true;
        if (ImGui::BeginTabItem("GPU Pass 与显存", nullptr, GpuTabFlags))
        {
            ImGui::Text("%s: %u   |   %s: %u   |   %s: ",
                LOCTEXT("Profiler_ActivePasses", "活跃 RDG Pass").ToString().c_str(), ActivePasses,
                LOCTEXT("Profiler_CulledPasses", "裁剪 Pass").ToString().c_str(), CulledPasses,
                LOCTEXT("Profiler_Validation", "Vulkan 验证错误").ToString().c_str());
            ImGui::SameLine();
            ImGui::TextColored(ValidationErrors == 0 ? ImVec4(0.35f, 0.92f, 0.55f, 1.0f) : ImVec4(1.0f, 0.35f, 0.35f, 1.0f),
                "%llu", static_cast<unsigned long long>(ValidationErrors));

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

            FRHIMemoryStats MemStats{};
            bool bHasMem = false;
            if (bUseFrozen)
            {
                MemStats = FrozenSnapshot.MemStats;
                bHasMem = FrozenSnapshot.bHasMemStats;
            }
            else if (GDynamicRHI)
            {
                bHasMem = GDynamicRHI->GetMemoryStats(MemStats);
            }

            if (bHasMem)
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

            if (ImGui::BeginTable("##ProfilerTable", 5,
                ImGuiTableFlags_BordersInnerH | ImGuiTableFlags_RowBg | ImGuiTableFlags_Resizable | ImGuiTableFlags_ScrollY))
            {
                ImGui::TableSetupScrollFreeze(0, 1);
                ImGui::TableSetupColumn("阶段 / Pass", ImGuiTableColumnFlags_WidthStretch, 0.34f);
                ImGui::TableSetupColumn("耗时占比", ImGuiTableColumnFlags_WidthStretch, 0.28f);
                ImGui::TableSetupColumn("GPU 耗时 (ms)", ImGuiTableColumnFlags_WidthFixed, 96.0f);
                ImGui::TableSetupColumn("瞬时显存", ImGuiTableColumnFlags_WidthFixed, 92.0f);
                ImGui::TableSetupColumn("持久化显存", ImGuiTableColumnFlags_WidthFixed, 96.0f);
                ImGui::TableHeadersRow();

                float MaxStageMs = 0.1f;
                for (const auto& S : Stats) { if (!S.bIsNull) MaxStageMs = std::max(MaxStageMs, S.GpuTimeMs); }
                ImDrawList* TDL = ImGui::GetWindowDrawList();

                for (const auto& S : Stats)
                {
                    const ImU32 StageCol = EditorUI::UiStageColor(S.StageId, S.bIsNull);
                    const ImU32 StageBgCol = EditorUI::UiStageColorMuted(S.StageId, S.bIsNull ? 18 : 44);

                    ImGui::TableNextRow();
                    ImGui::TableSetBgColor(ImGuiTableBgTarget_RowBg1, StageBgCol);
                    ImGui::TableSetColumnIndex(0);

                    const ImVec2 RowStart = ImGui::GetCursorScreenPos();
                    TDL->AddRectFilled(
                        ImVec2(RowStart.x - 2.0f, RowStart.y + 1.0f),
                        ImVec2(RowStart.x + 2.0f, RowStart.y + ImGui::GetTextLineHeight() + 3.0f),
                        StageCol);
                    ImGui::SetCursorScreenPos(ImVec2(RowStart.x + 5.0f, RowStart.y));

                    ImGui::PushStyleColor(ImGuiCol_Text, ImGui::ColorConvertU32ToFloat4(IM_COL32(242, 246, 252, 255)));
                    const ImGuiTreeNodeFlags Flags = ImGuiTreeNodeFlags_SpanFullWidth;
                    FString StageLabel = S.StageId + " (" + std::to_string(S.SubPassTimings.size()) + ")";
                    const bool bStageOpen = ImGui::TreeNodeEx(S.StageId.c_str(), Flags, "%s", StageLabel.c_str());
                    ImGui::PopStyleColor();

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
                        TDL->AddRectFilled(ImVec2(BP.x, BP.y + 3.0f), ImVec2(BP.x + BW * Frac, BP.y + 3.0f + BH), StageCol, 3.0f);
                        ImGui::Dummy(ImVec2(BW, BH + 6.0f));
                    }

                    char StageTransBuf[32]{};
                    char StagePersBuf[32]{};
                    FormatBytesCompact(S.TransientBytes, StageTransBuf, sizeof(StageTransBuf));
                    FormatBytesCompact(S.Footprint.GpuPersistentBytes, StagePersBuf, sizeof(StagePersBuf));

                    ImGui::TableSetColumnIndex(2);
                    ImGui::Text("%.3f ms", S.GpuTimeMs);
                    ImGui::TableSetColumnIndex(3);
                    ImGui::TextUnformatted(StageTransBuf);
                    ImGui::TableSetColumnIndex(4);
                    ImGui::TextUnformatted(StagePersBuf);

                    if (bStageOpen)
                    {
                        if (S.SubPassTimings.empty())
                        {
                            ImGui::TableNextRow();
                            ImGui::TableSetColumnIndex(0);
                            ImGui::TextDisabled(S.bIsNull ? "  (空 — 未启用 / 空实现)" : "  (空 — 当前帧未执行 GPU Pass)");
                            ImGui::TableSetColumnIndex(1); ImGui::TextDisabled("-");
                            ImGui::TableSetColumnIndex(2); ImGui::TextDisabled("-");
                            ImGui::TableSetColumnIndex(3); ImGui::TextDisabled("-");
                            ImGui::TableSetColumnIndex(4); ImGui::TextDisabled("-");
                        }
                        for (const auto& Sub : S.SubPassTimings)
                        {
                            const float Pct = (S.GpuTimeMs > 1e-4f) ? (Sub.GpuTimeMs / S.GpuTimeMs * 100.0f) : 0.0f;
                            const FString PassKey = S.StageId + "|" + Sub.PassName;
                            const FString PassDescZh = DescribePassActionChinese(Sub.PassName, Sub.ExecKind);

                            ImGui::TableNextRow();
                            ImGui::TableSetColumnIndex(0);
                            ImGui::PushID(static_cast<int>(Sub.ExecutionOrderIndex));
                            const bool bPassOpen = ImGui::TreeNodeEx(
                                "##PassNode",
                                ImGuiTreeNodeFlags_SpanFullWidth,
                                "%s", "");
                            ImGui::SameLine(0.0f, 4.0f);
                            const float KindStartX = ImGui::GetCursorPosX();
                            const float KindColW = ImGui::CalcTextSize("Rasterize").x + 8.0f;
                            const ImVec4 KindColor = ImGui::ColorConvertU32ToFloat4(GetExecKindColor(Sub.ExecKind));
                            ImGui::TextColored(KindColor, "%s", GetExecKindLabel(Sub.ExecKind));
                            ImGui::SameLine();
                            ImGui::SetCursorPosX(KindStartX + KindColW);
                            ImGui::PushStyleColor(ImGuiCol_Text, ImGui::ColorConvertU32ToFloat4(IM_COL32(242, 246, 252, 255)));
                            ImGui::Text("· %s", PassDescZh.c_str());
                            ImGui::PopStyleColor();

                            if (bPassOpen)
                            {
                                ActiveExpandedPassKeys.push_back(PassKey);
                            }

                            static TMap<FString, bool> SPassSplitSubOps;
                            const FString SplitKey = S.StageId + "|" + Sub.PassName + "#" + std::to_string(Sub.ExecutionOrderIndex);
                            bool& bShowEach = SPassSplitSubOps[SplitKey];

                            ImGui::TableSetColumnIndex(1);
                            ImGui::TextColored(KindColor, "%.1f%%", Pct);
                            ImGui::SameLine();
                            if (Sub.DrawCalls > 0 && Sub.Dispatches > 0)
                                ImGui::TextDisabled("绘制调用 %u 次 / 计算派发 %u 次", Sub.DrawCalls, Sub.Dispatches);
                            else if (Sub.DrawCalls > 0)
                                ImGui::TextDisabled("绘制调用 %u 次", Sub.DrawCalls);
                            else if (Sub.Dispatches > 0)
                                ImGui::TextDisabled("计算派发 %u 次", Sub.Dispatches);
                            else if (Sub.TransferOps > 0)
                                ImGui::TextDisabled("数据拷贝 %u 次", Sub.TransferOps);
                            else
                                ImGui::TextDisabled("执行序号 #%u", Sub.ExecutionOrderIndex);

                            if (Sub.SubOps.size() > 1)
                            {
                                ImGui::SameLine();
                                if (ImGui::SmallButton(bShowEach ? "查看总体" : "逐次查看"))
                                {
                                    bShowEach = !bShowEach;
                                }
                            }

                            char SubTransBuf[32]{};
                            char SubPersBuf[32]{};
                            FormatBytesCompact(Sub.TransientBytes, SubTransBuf, sizeof(SubTransBuf));
                            FormatBytesCompact(Sub.PersistentBytes, SubPersBuf, sizeof(SubPersBuf));

                            ImGui::TableSetColumnIndex(2);
                            ImGui::Text("%.3f ms", Sub.GpuTimeMs);
                            ImGui::TableSetColumnIndex(3);
                            ImGui::TextUnformatted(SubTransBuf);
                            ImGui::TableSetColumnIndex(4);
                            ImGui::TextUnformatted(SubPersBuf);

                            if (bPassOpen)
                            {
                                static TMap<FString, bool> SBufExpanded;
                                static TMap<FString, int> SBufStart;
                                static TMap<FString, int> SBufCount;

                                ImGui::TableNextRow();
                                ImGui::TableSetColumnIndex(0);
                                ImGui::TextDisabled("内部 Pass 名称: %s  |  执行序号: #%u%s",
                                    Sub.PassName.c_str(), Sub.ExecutionOrderIndex,
                                    bTimingAndVramOnly ? "  |  (已关闭资源回读 — 仅展示耗时、显存与资源列表)" : "");
                                ImGui::TextColored(ImVec4(0.45f, 0.78f, 1.0f, 1.0f), "输入 (%zu)", Sub.Inputs.size());
                                if (Sub.Inputs.empty())
                                {
                                    ImGui::TextDisabled("  (无)");
                                }
                                else
                                {
                                    for (const auto& InRes : Sub.Inputs)
                                    {
                                        DrawResourceCard(InRes, LookupPreviewTex, LookupBufferData,
                                            bUseFrozen ? &FrozenSnapshot.BufferSnapshots : nullptr,
                                            SBufExpanded, SBufStart, SBufCount,
                                            ActiveRequestedBuffers, Scale, bPaused, bTimingAndVramOnly, nullptr, OpenTextureViewer);
                                    }
                                }

                                ImGui::TableSetColumnIndex(1);
                                ImGui::TextColored(ImVec4(0.35f, 0.92f, 0.55f, 1.0f), "立即输出 (%zu)", Sub.Outputs.size());
                                if (Sub.Outputs.empty())
                                {
                                    ImGui::TextDisabled("  (无)");
                                }
                                else
                                {
                                    for (const auto& OutRes : Sub.Outputs)
                                    {
                                        DrawResourceCard(OutRes, LookupPreviewTex, LookupBufferData,
                                            bUseFrozen ? &FrozenSnapshot.BufferSnapshots : nullptr,
                                            SBufExpanded, SBufStart, SBufCount,
                                            ActiveRequestedBuffers, Scale, bPaused, bTimingAndVramOnly, nullptr, OpenTextureViewer);
                                    }
                                }

                                ImGui::TreePop();
                            }
                            if (bShowEach && Sub.SubOps.size() > 1)
                            {
                                static TMap<FString, bool> SSubBufExpanded;
                                static TMap<FString, int> SSubBufStart;
                                static TMap<FString, int> SSubBufCount;

                                for (size_t oi = 0; oi < Sub.SubOps.size(); ++oi)
                                {
                                    const auto& Op = Sub.SubOps[oi];
                                    const ERDGPassExecKind OpKind = GetSubOpExecKind(Op.Kind);
                                    const ImVec4 OpKindColor = ImGui::ColorConvertU32ToFloat4(GetExecKindColor(OpKind));
                                    const FString OpDescZh = DescribeSubOpActionChinese(Op);

                                    ImGui::PushID(static_cast<int>(10000 + oi));
                                    ImGui::TableNextRow();
                                    ImGui::TableSetColumnIndex(0);
                                    ImGui::Indent(14.0f);
                                    const bool bSubOpOpen = ImGui::TreeNodeEx("##SubOpNode", ImGuiTreeNodeFlags_SpanFullWidth, "%s", "");
                                    ImGui::SameLine(0.0f, 4.0f);
                                    const float OpKindStartX = ImGui::GetCursorPosX();
                                    const float OpKindColW = ImGui::CalcTextSize("Rasterize").x + 8.0f;
                                    ImGui::TextColored(OpKindColor, "%s", GetExecKindLabel(OpKind));
                                    ImGui::SameLine();
                                    ImGui::SetCursorPosX(OpKindStartX + OpKindColW);
                                    ImGui::PushStyleColor(ImGuiCol_Text, ImGui::ColorConvertU32ToFloat4(IM_COL32(242, 246, 252, 255)));
                                    ImGui::Text("· 第 %zu/%zu 次 · %s", oi + 1, Sub.SubOps.size(), OpDescZh.c_str());
                                    ImGui::PopStyleColor();
                                    ImGui::Unindent(14.0f);

                                    ImGui::TableSetColumnIndex(1);
                                    switch (Op.Kind)
                                    {
                                    case ERHISubOpKind::Dispatch:
                                        ImGui::TextDisabled("线程组 (%u, %u, %u)", Op.Param0, Op.Param1, Op.Param2);
                                        break;
                                    case ERHISubOpKind::DispatchIndirect:
                                        ImGui::TextDisabled("间接派发 (%s)", Op.ResourceHint.c_str());
                                        break;
                                    case ERHISubOpKind::Draw:
                                        ImGui::TextDisabled("绘制 %u 顶点 × %u 实例", Op.Param0, Op.Param1);
                                        break;
                                    case ERHISubOpKind::DrawIndexed:
                                        ImGui::TextDisabled("索引绘制 %u 索引 × %u 实例", Op.Param0, Op.Param1);
                                        break;
                                    case ERHISubOpKind::DrawIndirect:
                                    case ERHISubOpKind::DrawIndexedIndirect:
                                    case ERHISubOpKind::DrawMeshTasksIndirect:
                                        ImGui::TextDisabled("间接绘制 %u 次 (%s)", Op.Param0, Op.ResourceHint.c_str());
                                        break;
                                    case ERHISubOpKind::DrawIndexedIndirectCount:
                                        ImGui::TextDisabled("间接计数绘制 (上限 %u, %s)", Op.Param0, Op.ResourceHint.c_str());
                                        break;
                                    case ERHISubOpKind::CopyBuffer:
                                        ImGui::TextDisabled("拷贝 %s (%u 字节)", Op.ResourceHint.c_str(), Op.Param0);
                                        break;
                                    case ERHISubOpKind::FillBuffer:
                                        ImGui::TextDisabled("填充 %s (%u 字节, 值=%u)", Op.ResourceHint.c_str(), Op.Param0, Op.Param1);
                                        break;
                                    case ERHISubOpKind::UpdateBuffer:
                                        ImGui::TextDisabled("更新 %s (%u 字节)", Op.ResourceHint.c_str(), Op.Param0);
                                        break;
                                    }
                                    ImGui::TableSetColumnIndex(2); ImGui::TextDisabled("-");
                                    ImGui::TableSetColumnIndex(3); ImGui::TextDisabled("-");
                                    ImGui::TableSetColumnIndex(4); ImGui::TextDisabled("-");

                                    if (bSubOpOpen)
                                    {
                                        TArray<FRDGPassResourceRef> OpInputs;
                                        TArray<FRDGPassResourceRef> OpOutputs;
                                        ResolveSubOpResources(Op, Sub, OpInputs, OpOutputs);

                                        ImGui::TableNextRow();
                                        ImGui::TableSetColumnIndex(0);
                                        ImGui::Indent(28.0f);
                                        if (!Op.PipelineName.empty())
                                            ImGui::TextDisabled("内部管线: %s  |  父 Pass: %s", Op.PipelineName.c_str(), Sub.PassName.c_str());
                                        else
                                            ImGui::TextDisabled("父 Pass: %s  |  操作: %s", Sub.PassName.c_str(), OpDescZh.c_str());
                                        ImGui::TextColored(ImVec4(0.45f, 0.78f, 1.0f, 1.0f), "输入 (%zu)", OpInputs.size());
                                        ImGui::PushID("In");
                                        if (OpInputs.empty())
                                        {
                                            ImGui::TextDisabled("  (无)");
                                        }
                                        else
                                        {
                                            for (const auto& InRes : OpInputs)
                                            {
                                                DrawResourceCard(InRes, LookupPreviewTex, LookupBufferData,
                                                    bUseFrozen ? &FrozenSnapshot.BufferSnapshots : nullptr,
                                                    SSubBufExpanded, SSubBufStart, SSubBufCount,
                                                    ActiveRequestedBuffers, Scale, bPaused, bTimingAndVramOnly, nullptr, OpenTextureViewer);
                                            }
                                        }
                                        ImGui::PopID();
                                        ImGui::Unindent(28.0f);

                                        ImGui::TableSetColumnIndex(1);
                                        ImGui::TextColored(ImVec4(0.35f, 0.92f, 0.55f, 1.0f), "立即输出 (%zu)", OpOutputs.size());
                                        ImGui::PushID("Out");
                                        FBufferSnapshotData InlineData;
                                        const FBufferSnapshotData* InlinePtr = nullptr;
                                        if (Op.Kind == ERHISubOpKind::UpdateBuffer && !Op.InlineData.empty())
                                        {
                                            InlineData.TotalBufferBytes = Op.Param0;
                                            InlineData.ByteOffset = 0;
                                            InlineData.Bytes = Op.InlineData;
                                            InlinePtr = &InlineData;
                                        }
                                        if (OpOutputs.empty())
                                        {
                                            ImGui::TextDisabled("  (无)");
                                        }
                                        else
                                        {
                                            for (const auto& OutRes : OpOutputs)
                                            {
                                                DrawResourceCard(OutRes, LookupPreviewTex, LookupBufferData,
                                                    bUseFrozen ? &FrozenSnapshot.BufferSnapshots : nullptr,
                                                    SSubBufExpanded, SSubBufStart, SSubBufCount,
                                                    ActiveRequestedBuffers, Scale, bPaused, bTimingAndVramOnly, InlinePtr, OpenTextureViewer);
                                            }
                                        }
                                        ImGui::PopID();
                                        ImGui::TreePop();
                                    }
                                    ImGui::PopID();
                                }
                            }
                            ImGui::PopID();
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

    if (bTextureViewerOpen)
    {
        DrawFullscreenTextureViewer(Scale, LookupPreviewTex, LookupInspectTex, LookupTexturePixels);
    }
    return Result;
}

void SProfilerPanel::DrawFullscreenTextureViewer(
    float Scale,
    std::function<void*(const FString& SnapshotKey)> LookupPreviewTex,
    std::function<void*(const FTextureInspectRequest& Req)> LookupInspectTex,
    std::function<bool(const FString& SnapshotKey, FTexturePixelSnapshot& OutPixels)> LookupTexturePixels)
{
    const ImGuiViewport* VP = ImGui::GetMainViewport();
    ImGui::SetNextWindowPos(VP->WorkPos, ImGuiCond_Always);
    ImGui::SetNextWindowSize(VP->WorkSize, ImGuiCond_Always);
    const FString WinTitle = "全屏纹理检视器 · " + ViewerRes.Name + "###ProfilerTexViewer";
    if (!ImGui::Begin(WinTitle.c_str(), &bTextureViewerOpen,
        ImGuiWindowFlags_NoDocking | ImGuiWindowFlags_NoCollapse | ImGuiWindowFlags_NoScrollbar | ImGuiWindowFlags_NoScrollWithMouse))
    {
        ImGui::End();
        return;
    }

    char SizeBuf[32]{};
    FormatBytesCompact(ViewerRes.SizeBytes, SizeBuf, sizeof(SizeBuf));
    ImGui::Text("%s  (%s %ux%u Mips:%u | %s)",
        ViewerRes.Name.c_str(), GetPixelFormatShort(ViewerRes.Format),
        ViewerRes.Width, ViewerRes.Height, ViewerRes.MipLevels, SizeBuf);

    // Semantic preset selector tailored to the texture's actual content
    const TArray<FTexPresetOption> Presets = BuildTexturePresets(ViewerRes);
    ImGui::SameLine();
    ImGui::TextDisabled("|  预设:");
    for (const auto& P : Presets)
    {
        ImGui::SameLine();
        const bool bActive = (ViewerInspectMode == P.InspectMode && ViewerChannelMask == P.ChannelMask);
        if (bActive)
        {
            ImGui::PushStyleColor(ImGuiCol_Button, ImVec4(0.18f, 0.52f, 0.78f, 1.0f));
        }
        if (ImGui::SmallButton(P.Label))
        {
            ViewerInspectMode = P.InspectMode;
            ViewerChannelMask = P.ChannelMask;
        }
        if (bActive)
        {
            ImGui::PopStyleColor();
        }
    }

    // Independent R / G / B / A channel toggle buttons
    ImGui::SameLine();
    ImGui::TextDisabled("|  通道:");
    auto ToggleChan = [&](const char* Label, uint32 Bit, const ImVec4& Col)
    {
        ImGui::SameLine();
        const bool bOn = (ViewerChannelMask & Bit) != 0u;
        if (bOn) ImGui::PushStyleColor(ImGuiCol_Button, Col);
        if (ImGui::SmallButton(Label))
        {
            ViewerChannelMask ^= Bit;
            if (ViewerChannelMask == 0u) ViewerChannelMask = 0xFu;
        }
        if (bOn) ImGui::PopStyleColor();
    };
    ToggleChan("R", 1u, ImVec4(0.75f, 0.22f, 0.22f, 1.0f));
    ToggleChan("G", 2u, ImVec4(0.22f, 0.68f, 0.28f, 1.0f));
    ToggleChan("B", 4u, ImVec4(0.22f, 0.42f, 0.80f, 1.0f));
    ToggleChan("A", 8u, ImVec4(0.55f, 0.55f, 0.60f, 1.0f));

    ImGui::SameLine();
    if (ImGui::SmallButton("适应窗口"))
    {
        ViewerZoom = 1.0f;
        ViewerPanX = 0.0f;
        ViewerPanY = 0.0f;
    }
    ImGui::SameLine();
    if (ImGui::SmallButton("1:1"))
    {
        ViewerZoom = 1.0f;
        ViewerPanX = 0.0f;
        ViewerPanY = 0.0f;
        bViewerFitOnce = false;
    }
    ImGui::SameLine();
    if (ImGui::SmallButton("关闭 (ESC)"))
    {
        bTextureViewerOpen = false;
    }

    ImGui::Separator();

    const float FooterH = 74.0f * Scale;
    const ImVec2 Avail = ImGui::GetContentRegionAvail();
    const ImVec2 CanvasSize(std::max(64.0f, Avail.x), std::max(64.0f, Avail.y - FooterH));
    const ImVec2 CanvasPos = ImGui::GetCursorScreenPos();

    const FTextureInspectRequest Req = GetActiveTextureInspectRequest();
    void* TexId = LookupInspectTex ? LookupInspectTex(Req) : nullptr;
    if (!TexId && LookupPreviewTex)
    {
        TexId = LookupPreviewTex(ViewerSnapshotKey);
    }

    ImGui::InvisibleButton("##TexViewerCanvas", CanvasSize, ImGuiButtonFlags_MouseButtonLeft);
    const bool bHovered = ImGui::IsItemHovered();
    const bool bActive = ImGui::IsItemActive();
    const ImGuiIO& IO = ImGui::GetIO();

    if (bHovered && std::abs(IO.MouseWheel) > 0.0f)
    {
        const float Factor = (IO.MouseWheel > 0.0f) ? 1.25f : 0.8f;
        ViewerZoom = std::clamp(ViewerZoom * Factor, 0.25f, 32.0f);
    }
    if (bActive && ImGui::IsMouseDragging(ImGuiMouseButton_Left))
    {
        ViewerPanX += IO.MouseDelta.x;
        ViewerPanY += IO.MouseDelta.y;
    }

    const float Aspect = (ViewerRes.Height > 0) ? (static_cast<float>(ViewerRes.Width) / static_cast<float>(ViewerRes.Height)) : (16.0f / 9.0f);
    float BaseW = CanvasSize.x;
    float BaseH = BaseW / std::max(0.1f, Aspect);
    if (BaseH > CanvasSize.y)
    {
        BaseH = CanvasSize.y;
        BaseW = BaseH * Aspect;
    }
    const float DrawW = BaseW * ViewerZoom;
    const float DrawH = BaseH * ViewerZoom;
    const ImVec2 ImgMin(
        CanvasPos.x + (CanvasSize.x - DrawW) * 0.5f + ViewerPanX,
        CanvasPos.y + (CanvasSize.y - DrawH) * 0.5f + ViewerPanY);
    const ImVec2 ImgMax(ImgMin.x + DrawW, ImgMin.y + DrawH);

    ImDrawList* DL = ImGui::GetWindowDrawList();
    DL->PushClipRect(CanvasPos, ImVec2(CanvasPos.x + CanvasSize.x, CanvasPos.y + CanvasSize.y), true);
    DL->AddRectFilled(CanvasPos, ImVec2(CanvasPos.x + CanvasSize.x, CanvasPos.y + CanvasSize.y), IM_COL32(18, 20, 24, 255));
    if (TexId)
    {
        DL->AddImage(reinterpret_cast<ImTextureID>(TexId), ImgMin, ImgMax);
    }
    DL->AddRect(ImgMin, ImgMax, IM_COL32(90, 100, 118, 180));

    float NormU = -1.0f;
    float NormV = -1.0f;
    if (bHovered && DrawW > 1.0f && DrawH > 1.0f)
    {
        const float U = (IO.MousePos.x - ImgMin.x) / DrawW;
        const float V = (IO.MousePos.y - ImgMin.y) / DrawH;
        if (U >= 0.0f && U <= 1.0f && V >= 0.0f && V <= 1.0f)
        {
            NormU = U;
            NormV = V;
            DL->AddLine(ImVec2(IO.MousePos.x, ImgMin.y), ImVec2(IO.MousePos.x, ImgMax.y), IM_COL32(255, 255, 255, 70));
            DL->AddLine(ImVec2(ImgMin.x, IO.MousePos.y), ImVec2(ImgMax.x, IO.MousePos.y), IM_COL32(255, 255, 255, 70));
        }
    }
    DL->PopClipRect();

    // Pixel Inspector footer
    ImGui::Separator();
    FTexturePixelSnapshot Pix{};
    const bool bHasPix = LookupTexturePixels && LookupTexturePixels(ViewerSnapshotKey, Pix) &&
                         Pix.Width > 0 && Pix.Height > 0 &&
                         Pix.RGBA32F.size() >= static_cast<size_t>(Pix.Width) * static_cast<size_t>(Pix.Height) * 4ull;
    if (NormU >= 0.0f && bHasPix)
    {
        const uint32 px = std::min(Pix.Width - 1u, static_cast<uint32>(NormU * static_cast<float>(Pix.Width)));
        const uint32 py = std::min(Pix.Height - 1u, static_cast<uint32>(NormV * static_cast<float>(Pix.Height)));
        const uint32 OrigX = std::min(std::max(1u, Pix.OrigWidth) - 1u, static_cast<uint32>(NormU * static_cast<float>(Pix.OrigWidth)));
        const uint32 OrigY = std::min(std::max(1u, Pix.OrigHeight) - 1u, static_cast<uint32>(NormV * static_cast<float>(Pix.OrigHeight)));
        const size_t Idx = (static_cast<size_t>(py) * static_cast<size_t>(Pix.Width) + static_cast<size_t>(px)) * 4ull;
        const float R = Pix.RGBA32F[Idx + 0];
        const float G = Pix.RGBA32F[Idx + 1];
        const float B = Pix.RGBA32F[Idx + 2];
        const float A = Pix.RGBA32F[Idx + 3];

        ImGui::Text("像素 (%u, %u)  [缩放 %.2fx]  |  原始 RGBA = (%.4f, %.4f, %.4f, %.4f)", OrigX, OrigY, ViewerZoom, R, G, B, A);
        if (ViewerRes.Name.find("NormalRoughness") != FString::npos)
        {
            float NX = 0, NY = 0, NZ = 1;
            DecodeOctNormalCPU(R, G, NX, NY, NZ);
            ImGui::TextColored(ImVec4(0.55f, 0.85f, 0.95f, 1.0f),
                "语义: 法线 = (%.3f, %.3f, %.3f)  |  粗糙度 = %.3f  |  清漆 = %.3f", NX, NY, NZ, B, A);
        }
        else if (ViewerRes.Name.find("AlbedoMetallic") != FString::npos)
        {
            ImGui::TextColored(ImVec4(0.55f, 0.85f, 0.95f, 1.0f),
                "语义: 基础色 = (%.3f, %.3f, %.3f)  |  金属度 = %.3f", R, G, B, A);
        }
        else if (ViewerRes.Name.find("EmissiveAO") != FString::npos)
        {
            ImGui::TextColored(ImVec4(0.55f, 0.85f, 0.95f, 1.0f),
                "语义: 自发光 = (%.3f, %.3f, %.3f)  |  环境遮蔽 AO = %.3f", R, G, B, A);
        }
        else if (ViewerRes.Format == EPixelFormat::R32_UINT || ViewerRes.Name.find("VisibilityBuffer") != FString::npos || ViewerRes.Name.find("VisBuffer64") != FString::npos)
        {
            ImGui::TextColored(ImVec4(0.55f, 0.85f, 0.95f, 1.0f),
                "语义: VisID = %.0f  |  可见簇ID (ClusterID) = %.0f  |  局部三角ID (TriID) = %.0f  |  有效 = %s",
                R, G, B, A > 0.5f ? "是" : "否");
        }
        else if (ViewerRes.Format == EPixelFormat::D32_SFLOAT || ViewerRes.Name.find("HiZ") != FString::npos)
        {
            const float LinearCm = (R > 1e-6f) ? (Pix.NearZ / R) : 0.0f;
            ImGui::TextColored(ImVec4(0.55f, 0.85f, 0.95f, 1.0f),
                "语义: Reverse-Z = %.6f  |  线性深度 = %.1f cm (%.2f m)", R, LinearCm, LinearCm * 0.01f);
        }
        else if (ViewerRes.Name.find("MotionVector") != FString::npos)
        {
            ImGui::TextColored(ImVec4(0.55f, 0.85f, 0.95f, 1.0f),
                "语义: dUV = (%.5f, %.5f)  |  屏幕位移 ≈ (%.2f, %.2f) px",
                R, G, R * static_cast<float>(Pix.OrigWidth), G * static_cast<float>(Pix.OrigHeight));
        }
        else
        {
            const float Lum = R * 0.2126f + G * 0.7152f + B * 0.0722f;
            ImGui::TextColored(ImVec4(0.55f, 0.85f, 0.95f, 1.0f),
                "语义: 亮度 Luminance = %.4f  |  滚轮缩放 / 左键拖拽平移 / ESC 关闭", Lum);
        }
    }
    else
    {
        ImGui::TextDisabled("将鼠标移到纹理上查看像素精确值与语义解码  |  滚轮缩放 (%.2fx)  |  左键拖拽平移  |  ESC 关闭", ViewerZoom);
    }

    ImGui::End();
}

