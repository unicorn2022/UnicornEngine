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

    // 1. Top KPI row: Scene Geometry Stats (left) + Pipeline Time-Hiding Summary (right), 2 clean lines per column
    if (ImGui::BeginTable("##PipelineKPITable", 2, ImGuiTableFlags_SizingStretchProp | ImGuiTableFlags_BordersInnerV))
    {
        ImGui::TableSetupColumn("Geo", ImGuiTableColumnFlags_WidthStretch, 0.42f);
        ImGui::TableSetupColumn("Pipe", ImGuiTableColumnFlags_WidthStretch, 0.58f);
        ImGui::TableNextRow();

        ImGui::TableSetColumnIndex(0);
        ImGui::TextDisabled("当前场景几何统计 (Scene Geometry Stats)");
        ImGui::Text("面片: %s (可见 %s) | 顶点: %s (去重 %s)",
            FormatCountCompact(SceneStats.TotalTriangles).c_str(),
            FormatCountCompact(SceneStats.VisibleTriangles).c_str(),
            FormatCountCompact(SceneStats.TotalVertices).c_str(),
            FormatCountCompact(SceneStats.UniqueMeshVertices).c_str());
        if (SceneStats.bHasGpuCullStats && SceneStats.TotalClusters > 0)
        {
            const float CullPct = (static_cast<float>(SceneStats.CulledClusters) / static_cast<float>(SceneStats.TotalClusters)) * 100.0f;
            ImGui::Text("实例: %u/%u | Clusters(GPU): %u/%u (剔除 %u, %.1f%%)",
                SceneStats.VisibleInstances, SceneStats.TotalInstances,
                SceneStats.VisibleClusters, SceneStats.TotalClusters,
                SceneStats.CulledClusters, CullPct);
        }
        else
        {
            ImGui::Text("实例: %u/%u | Meshlets: %s/%s",
                SceneStats.VisibleInstances, SceneStats.TotalInstances,
                FormatCountCompact(SceneStats.VisibleMeshlets).c_str(),
                FormatCountCompact(SceneStats.TotalMeshlets).c_str());
        }

        ImGui::TableSetColumnIndex(1);
        ImGui::TextDisabled("三线程流水线时间掩盖统计 (Pipeline Time-Hiding)");
        ImGui::Text("全链路串行: %.2f ms (GT %.2f + RT %.2f + RHI %.2f + GPU %.2f) | 帧周期: %.2f ms (%.1f FPS)",
            Summary.SerialSumMs, Summary.AvgGTMs, Summary.AvgRTMs, Summary.AvgRHIMs, Summary.AvgGPUMs,
            Summary.ActualFrameMs, Summary.ActualFrameMs > 0.01f ? (1000.0f / Summary.ActualFrameMs) : 0.0f);
        ImGui::TextColored(ImVec4(0.13f, 0.77f, 0.37f, 1.0f),
            "掩盖耗时: -%.2f ms (%.1f%%) | 并行加速比: %.2fx",
            Summary.HiddenMs, Summary.HiddenRatioPct, Summary.Speedup);
        ImGui::SameLine();
        const char* BottleneckLabel =
            Summary.BottleneckLane == EThreadLane::GameThread   ? "GT Bound" :
            Summary.BottleneckLane == EThreadLane::RenderThread ? "RT Bound" :
            Summary.BottleneckLane == EThreadLane::RHIThread    ? "RHI Bound" : "GPU Bound";
        ImGui::TextColored(ImVec4(0.96f, 0.62f, 0.04f, 1.0f), "  [%s]", BottleneckLabel);
        ImGui::EndTable();
    }

    ImGui::Separator();

    // Compute a compact 3-frame wall-clock concurrent window [T0Us, TMaxUs] anchored on the
    // latest RHI-completed frame while drawing ALL overlapping frames (including concurrent GT/RT).
    size_t LastCompleteIdx = Frames.empty() ? 0 : (Frames.size() - 1);
    for (size_t i = Frames.size(); i > 0; --i)
    {
        bool bHasRHI = false;
        for (const auto& S : Frames[i - 1].Spans)
        {
            if (S.Lane == EThreadLane::RHIThread && S.Depth == 0)
            {
                bHasRHI = true;
                break;
            }
        }
        if (bHasRHI)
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

    DL->AddRectFilled(CanvasPos, CanvasEnd, IM_COL32(24, 26, 31, 255), 4.0f);
    DL->AddRect(CanvasPos, CanvasEnd, IM_COL32(50, 54, 64, 255), 4.0f);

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
    const float LaneH = (CanvasEnd.y - LaneAreaY0 - 4.0f) * 0.25f;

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
    for (int L = 0; L < 4; ++L)
    {
        const float Ly = LaneAreaY0 + L * LaneH;
        if (L > 0)
            DL->AddLine(ImVec2(CanvasPos.x, Ly), ImVec2(CanvasEnd.x, Ly), IM_COL32(40, 44, 53, 255));
        DL->AddText(ImVec2(CanvasPos.x + 10.0f, Ly + LaneH * 0.5f - 8.0f),
            IM_COL32(216, 220, 228, 255), FThreadTimelineProfiler::GetLaneName(static_cast<EThreadLane>(L)));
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
        const int L = static_cast<int>(Ev.Lane);
        const float Ly = LaneAreaY0 + L * LaneH;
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
    const auto GTInts = CollectLaneIntervals(EThreadLane::GameThread);
    const auto RTInts = CollectLaneIntervals(EThreadLane::RenderThread);
    const auto RHIInts = CollectLaneIntervals(EThreadLane::RHIThread);
    for (const auto& g : GTInts)
    {
        for (const auto& r : RTInts)
        {
            const double OS = std::max(g.S, r.S);
            const double OE = std::min(g.E, r.E);
            if (OE <= OS) continue;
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

    // Handoff arrows (GT -> RT -> RHI -> GPU) for each frame
    if (bShowHandoffArrows)
    {
        for (size_t Fi = 0; Fi < Frames.size(); ++Fi)
        {
            const bool bHi = bLockHighlight && (Frames[Fi].FrameIndex == HoveredFrameIdx);
            const bool bDim = bLockHighlight && !bHi;
            const ImU32 ACol = bHi ? IM_COL32(34, 211, 238, 245) : (bDim ? IM_COL32(148, 163, 184, 55) : IM_COL32(148, 163, 184, 165));
            for (size_t L = 0; L < 3; ++L)
            {
                const auto& Src = FrameAnchors[Fi][L];
                const auto& Dst = FrameAnchors[Fi][L + 1];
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
        for (int L = 0; L < 4; ++L)
        {
            const auto Lane = static_cast<EThreadLane>(L);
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
    bool bFocusTimelineTab)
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
        if (ImGui::BeginTabItem("三线程流水线", nullptr, TimelineFlags))
        {
            DrawThreeThreadTimelineTab(SceneStats);
            ImGui::EndTabItem();
        }

        if (ImGui::BeginTabItem("GPU Pass 与显存"))
        {
            ImGui::Text("%s: %u   |   %s: %u   |   %s: %.2f MB   |   %s: ",
                LOCTEXT("Profiler_ActivePasses", "活跃 RDG Pass").ToString().c_str(), ActivePasses,
                LOCTEXT("Profiler_CulledPasses", "裁剪 Pass").ToString().c_str(), CulledPasses,
                LOCTEXT("Profiler_PeakTransient", "瞬态显存峰值").ToString().c_str(),
                static_cast<double>(PeakTransientBytes) / (1024.0 * 1024.0),
                LOCTEXT("Profiler_Validation", "Vulkan 验证错误").ToString().c_str());
            ImGui::SameLine();
            ImGui::TextColored(ValidationErrors == 0 ? ImVec4(0.35f, 0.92f, 0.55f, 1.0f) : ImVec4(1.0f, 0.35f, 0.35f, 1.0f),
                "%llu", static_cast<unsigned long long>(ValidationErrors));

            const float RealGpuFrameMs = GDynamicRHI ? GDynamicRHI->GetLastFrameGpuTotalMs() : 0.0f;
            float SumPassMs = 0.0f;
            for (const auto& S : Stats) { if (!S.bIsNull) SumPassMs += S.GpuTimeMs; }
            ImGui::TextDisabled("真实 GPU 帧总跨度 (FrameBegin~End): %.2f ms   |   各阶段跨度累计 (含并行重叠): %.2f ms",
                RealGpuFrameMs, SumPassMs);
            ImGui::Separator();
            if (ImGui::BeginTable("##ProfilerTable", 4, ImGuiTableFlags_Borders | ImGuiTableFlags_RowBg | ImGuiTableFlags_Resizable))
            {
                ImGui::TableSetupColumn(LOCTEXT("Profiler_Stage", "阶段").ToString().c_str());
                ImGui::TableSetupColumn(LOCTEXT("Profiler_Impl", "当前实现").ToString().c_str());
                ImGui::TableSetupColumn(LOCTEXT("Profiler_Time", "单阶段跨度 (ms)").ToString().c_str());
                ImGui::TableSetupColumn(LOCTEXT("Profiler_VRAM", "持久化显存").ToString().c_str());
                ImGui::TableHeadersRow();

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
                        ImGui::TextDisabled("%s", S.ImplTypeName.c_str());
                    else
                        ImGui::TextUnformatted(S.ImplTypeName.c_str());
                    ImGui::TableSetColumnIndex(2);
                    ImGui::Text("%.3f", S.GpuTimeMs);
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
                            ImGui::TextDisabled("子 Pass");
                            ImGui::TableSetColumnIndex(2);
                            ImGui::Text("%.3f (%.1f%%)", Sub.GpuTimeMs, Pct);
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

