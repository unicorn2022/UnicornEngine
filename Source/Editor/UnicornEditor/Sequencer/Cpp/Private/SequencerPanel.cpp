#include "SequencerPanel.h"
#include "Localization/LocalizationManager.h"
#include "Misc/Paths.h"

#include <imgui.h>
#include <algorithm>
#include <cmath>
#include <cstdio>

namespace
{
    const char* SeqNodeBadge(ESceneNodeType T)
    {
        switch (T)
        {
        case ESceneNodeType::Folder:           return "[组]";
        case ESceneNodeType::Camera:           return "[机]";
        case ESceneNodeType::DirectionalLight: return "[日]";
        case ESceneNodeType::PointLight:       return "[灯]";
        case ESceneNodeType::StaticMesh:       return "[模]";
        case ESceneNodeType::PostProcessAndGI: return "[环]";
        case ESceneNodeType::SkyAtmosphere:    return "[云]";
        case ESceneNodeType::ParticleEmitter:  return "[粒]";
        case ESceneNodeType::Billboard:        return "[牌]";
        case ESceneNodeType::Decal:            return "[贴]";
        case ESceneNodeType::TranslucentMesh:  return "[透]";
        case ESceneNodeType::SkeletalMesh:     return "[骨]";
        case ESceneNodeType::Vegetation:       return "[植]";
        default:                               return "[点]";
        }
    }

    ImU32 SeqKeyColor(EKeyInterpMode Mode, bool bSelected, bool bHovered)
    {
        if (bSelected) return IM_COL32(255, 224, 72, 255);
        if (bHovered)  return IM_COL32(105, 232, 255, 255);
        switch (Mode)
        {
        case EKeyInterpMode::Linear:     return IM_COL32(108, 198, 255, 255);
        case EKeyInterpMode::SmoothStep: return IM_COL32(255, 168, 76, 255);
        case EKeyInterpMode::Step:       return IM_COL32(228, 128, 255, 255);
        default:                         return IM_COL32(255, 168, 76, 255);
        }
    }

    void DrawDiamond(ImDrawList* DL, ImVec2 Center, float Radius, ImU32 FillCol, ImU32 OutlineCol, float Thickness = 1.4f)
    {
        ImVec2 Pts[4] = {
            ImVec2(Center.x, Center.y - Radius),
            ImVec2(Center.x + Radius, Center.y),
            ImVec2(Center.x, Center.y + Radius),
            ImVec2(Center.x - Radius, Center.y)
        };
        DL->AddConvexPolyFilled(Pts, 4, FillCol);
        DL->AddPolyline(Pts, 4, OutlineCol, ImDrawFlags_Closed, Thickness);
    }

    int32 FindKeyframeIndexByTime(const FTransformTrack& Track, float TargetTime)
    {
        int32 BestIdx = -1;
        float BestDiff = 1e9f;
        for (size_t i = 0; i < Track.Keyframes.size(); ++i)
        {
            const float Diff = std::abs(Track.Keyframes[i].Time - TargetTime);
            if (Diff < BestDiff)
            {
                BestDiff = Diff;
                BestIdx = static_cast<int32>(i);
            }
        }
        return BestIdx;
    }

    float ChooseMajorTickStep(float Duration, float TimelineWidth)
    {
        const float MinPxPerTick = 64.0f;
        const float Candidates[] = { 0.25f, 0.5f, 1.0f, 2.0f, 5.0f, 10.0f, 15.0f, 30.0f, 60.0f };
        for (float Step : Candidates)
        {
            if ((Step / std::max(0.1f, Duration)) * TimelineWidth >= MinPxPerTick)
            {
                return Step;
            }
        }
        return 60.0f;
    }
}

FSequencerPanelResult SSequencerPanel::Draw(UWorld& World, uint64& InOutSelectedNodeId, float DeltaSec)
{
    FSequencerPanelResult Res;
    if (StatusToastTimer > 0.0f)
    {
        StatusToastTimer = std::max(0.0f, StatusToastTimer - DeltaSec);
    }

    const FString Title = LOCTEXT("Panel_Sequencer", "动画序列").ToString() + "###SequencerPanel";
    if (!ImGui::Begin(Title.c_str()))
    {
        ImGui::End();
        return Res;
    }

    FAnimationSequence& Seq = World.AnimationSequence;
    const FString DefaultSeqPath = FPaths::ContentDir() + "/Engine/Sequences/Default.useq";

    auto ShowToast = [&](const FString& Msg)
    {
        StatusToast = Msg;
        StatusToastTimer = 3.0f;
    };

    // ------------------------------------------------------------------------
    // 1. Top Transport & Sequence Controls
    // ------------------------------------------------------------------------
    if (Seq.bPlaying)
    {
        ImGui::PushStyleColor(ImGuiCol_Button, ImVec4(0.75f, 0.45f, 0.12f, 0.95f));
        if (ImGui::SmallButton(LOCTEXT("Seq_Pause", "暂停").ToString().c_str()))
        {
            Seq.bPlaying = false;
        }
        ImGui::PopStyleColor();
    }
    else
    {
        ImGui::PushStyleColor(ImGuiCol_Button, ImVec4(0.16f, 0.54f, 0.28f, 0.95f));
        if (ImGui::SmallButton(LOCTEXT("Seq_Play", "播放").ToString().c_str()))
        {
            Seq.bPlaying = true;
        }
        ImGui::PopStyleColor();
    }

    ImGui::SameLine();
    if (ImGui::SmallButton(LOCTEXT("Seq_Stop", "停止").ToString().c_str()))
    {
        Seq.bPlaying = false;
        Seq.CurrentTime = 0.0f;
        Res.bSequenceModifiedOrScrubbed = true;
    }

    ImGui::SameLine();
    ImGui::Checkbox(LOCTEXT("Seq_Loop", "循环").ToString().c_str(), &Seq.bLoop);
    ImGui::SameLine();
    ImGui::Checkbox(LOCTEXT("Seq_AutoKey", "自动关键帧").ToString().c_str(), &Seq.bAutoKey);

    ImGui::SameLine();
    ImGui::SetNextItemWidth(76.0f);
    if (ImGui::DragFloat("时间(s)##SeqCurTime", &Seq.CurrentTime, 0.02f, 0.0f, std::max(0.1f, Seq.Duration), "%.2f"))
    {
        Seq.CurrentTime = std::clamp(Seq.CurrentTime, 0.0f, std::max(0.1f, Seq.Duration));
        Res.bSequenceModifiedOrScrubbed = true;
    }

    ImGui::SameLine();
    ImGui::SetNextItemWidth(68.0f);
    if (ImGui::DragFloat("时长(s)##SeqDur", &Seq.Duration, 0.1f, 0.5f, 120.0f, "%.1f"))
    {
        Seq.Duration = std::clamp(Seq.Duration, 0.5f, 120.0f);
        Seq.CurrentTime = std::clamp(Seq.CurrentTime, 0.0f, Seq.Duration);
        Res.bSequenceModifiedOrScrubbed = true;
    }

    ImGui::SameLine();
    ImGui::SetNextItemWidth(58.0f);
    ImGui::DragFloat("倍速##SeqRate", &Seq.PlaybackRate, 0.05f, 0.1f, 4.0f, "%.2fx");

    ImGui::SameLine();
    if (ImGui::SmallButton(LOCTEXT("Seq_AddTrack", "+ 添加选中节点轨道").ToString().c_str()))
    {
        if (FSceneNode* SelNode = World.FindNode(InOutSelectedNodeId))
        {
            if (SelNode->Type != ESceneNodeType::PostProcessAndGI && SelNode->Type != ESceneNodeType::SkyAtmosphere)
            {
                FTransformTrack* Tr = Seq.FindOrAddTrack(SelNode->Id, SelNode->Name);
                SelectedTrackNodeId = SelNode->Id;
                if (Tr && Tr->Keyframes.empty())
                {
                    SelectedKeyIndex = Tr->AddOrUpdateKeyframe(Seq.CurrentTime, SelNode->Transform, EKeyInterpMode::SmoothStep);
                    Res.bSequenceModifiedOrScrubbed = true;
                }
                ShowToast("已添加轨道: " + SelNode->Name);
            }
            else
            {
                ShowToast("提示: 该全局节点不支持 Transform 轨道");
            }
        }
    }

    ImGui::SameLine();
    if (ImGui::SmallButton(LOCTEXT("Seq_AddKey", "◆ 插入关键帧 (K)").ToString().c_str()))
    {
        if (FSceneNode* SelNode = World.FindNode(InOutSelectedNodeId))
        {
            if (SelNode->Type != ESceneNodeType::PostProcessAndGI && SelNode->Type != ESceneNodeType::SkyAtmosphere)
            {
                if (FTransformTrack* Tr = Seq.FindOrAddTrack(SelNode->Id, SelNode->Name))
                {
                    SelectedTrackNodeId = SelNode->Id;
                    SelectedKeyIndex = Tr->AddOrUpdateKeyframe(Seq.CurrentTime, SelNode->Transform, EKeyInterpMode::SmoothStep);
                    Res.bSequenceModifiedOrScrubbed = true;
                    ShowToast("已插入关键帧: " + SelNode->Name);
                }
            }
        }
    }

    ImGui::SameLine();
    if (ImGui::SmallButton(LOCTEXT("Seq_Save", "保存序列").ToString().c_str()))
    {
        ShowToast(Seq.SaveToFile(DefaultSeqPath) ? "已保存 Default.useq" : "保存失败");
    }
    ImGui::SameLine();
    if (ImGui::SmallButton(LOCTEXT("Seq_Reload", "加载序列").ToString().c_str()))
    {
        if (Seq.LoadFromFile(DefaultSeqPath, World))
        {
            SelectedKeyIndex = -1;
            Res.bSequenceModifiedOrScrubbed = true;
            ShowToast("已加载 Default.useq");
        }
        else
        {
            ShowToast("未找到 Default.useq");
        }
    }

    if (StatusToastTimer > 0.0f && !StatusToast.empty())
    {
        ImGui::SameLine();
        ImGui::TextColored(ImVec4(0.38f, 0.90f, 0.72f, 1.0f), "| %s", StatusToast.c_str());
    }
    ImGui::SameLine();
    ImGui::TextDisabled("| 轨道: %zu", Seq.Tracks.size());

    ImGui::Separator();

    // ------------------------------------------------------------------------
    // 2. Main Split Area: Track List (Left) + Interactive Timeline (Right)
    // ------------------------------------------------------------------------
    const bool bHasSelectedKey = [&]()
    {
        if (const FTransformTrack* T = Seq.FindTrack(SelectedTrackNodeId))
        {
            return SelectedKeyIndex >= 0 && static_cast<size_t>(SelectedKeyIndex) < T->Keyframes.size();
        }
        return false;
    }();
    const float InspectorH = bHasSelectedKey ? 62.0f : 0.0f;
    const float AvailH = std::max(80.0f, ImGui::GetContentRegionAvail().y - InspectorH);
    const float LeftColW = 240.0f;
    const float RulerH = 26.0f;
    const float RowH = 28.0f;
    const float SafeDuration = std::max(0.1f, Seq.Duration);

    ImGui::BeginChild("##SeqScrollArea", ImVec2(0.0f, AvailH), false, ImGuiWindowFlags_HorizontalScrollbar);

    const ImVec2 AreaOrigin = ImGui::GetCursorScreenPos();
    const float TotalW = std::max(460.0f, ImGui::GetContentRegionAvail().x);
    const float TimelineW = std::max(200.0f, TotalW - LeftColW - 12.0f);
    const float TimelineX = AreaOrigin.x + LeftColW + 6.0f;
    const float ContentH = std::max(AvailH - 6.0f, RulerH + static_cast<float>(std::max<size_t>(1, Seq.Tracks.size())) * RowH + 8.0f);

    ImDrawList* DL = ImGui::GetWindowDrawList();
    const ImVec2 MousePos = ImGui::GetIO().MousePos;
    const bool bMouseClickedL = ImGui::IsMouseClicked(ImGuiMouseButton_Left);
    const bool bMouseClickedR = ImGui::IsMouseClicked(ImGuiMouseButton_Right);
    const bool bMouseDownL = ImGui::IsMouseDown(ImGuiMouseButton_Left);

    auto TimeToX = [&](float T) -> float
    {
        return TimelineX + (std::clamp(T, 0.0f, SafeDuration) / SafeDuration) * TimelineW;
    };
    auto XToTime = [&](float X) -> float
    {
        return std::clamp(((X - TimelineX) / std::max(TimelineW, 1.0f)) * SafeDuration, 0.0f, SafeDuration);
    };

    // Ruler header background
    DL->AddRectFilled(
        ImVec2(AreaOrigin.x, AreaOrigin.y),
        ImVec2(AreaOrigin.x + LeftColW, AreaOrigin.y + RulerH),
        IM_COL32(30, 34, 42, 255));
    DL->AddText(ImVec2(AreaOrigin.x + 8.0f, AreaOrigin.y + 5.0f), IM_COL32(205, 212, 224, 255), "轨道列表 (Node)");

    DL->AddRectFilled(
        ImVec2(TimelineX, AreaOrigin.y),
        ImVec2(TimelineX + TimelineW, AreaOrigin.y + RulerH),
        IM_COL32(24, 28, 36, 255));

    // Ruler ticks & labels
    const float MajorStep = ChooseMajorTickStep(SafeDuration, TimelineW);
    const float MinorStep = MajorStep * 0.25f;
    for (float T = 0.0f; T <= SafeDuration + 0.001f; T += MinorStep)
    {
        const float X = TimeToX(T);
        const bool bMajor = std::abs(std::fmod(T + 0.001f, MajorStep)) < 0.01f;
        DL->AddLine(
            ImVec2(X, AreaOrigin.y + (bMajor ? 4.0f : 16.0f)),
            ImVec2(X, AreaOrigin.y + RulerH),
            bMajor ? IM_COL32(140, 150, 168, 255) : IM_COL32(72, 80, 96, 200),
            bMajor ? 1.2f : 1.0f);
        if (bMajor && X < TimelineX + TimelineW - 18.0f)
        {
            char TickLabel[32]{};
            std::snprintf(TickLabel, sizeof(TickLabel), "%.1fs", T);
            DL->AddText(ImVec2(X + 3.0f, AreaOrigin.y + 3.0f), IM_COL32(196, 204, 218, 255), TickLabel);
        }
    }

    // Ruler scrub interaction
    ImGui::SetCursorScreenPos(ImVec2(TimelineX, AreaOrigin.y));
    ImGui::InvisibleButton("##SeqRulerScrub", ImVec2(TimelineW, RulerH));
    if (ImGui::IsItemActive() || (ImGui::IsItemHovered() && bMouseClickedL))
    {
        bScrubbingRuler = true;
    }
    if (bScrubbingRuler)
    {
        if (!bMouseDownL)
        {
            bScrubbingRuler = false;
        }
        else
        {
            Seq.CurrentTime = XToTime(MousePos.x);
            Seq.bPlaying = false;
            Res.bSequenceModifiedOrScrubbed = true;
        }
    }

    // Track rows
    uint64 PendingRemoveTrackId = 0;
    const float TracksStartY = AreaOrigin.y + RulerH;

    if (Seq.Tracks.empty())
    {
        DL->AddRectFilled(
            ImVec2(TimelineX, TracksStartY),
            ImVec2(TimelineX + TimelineW, TracksStartY + RowH * 2.0f),
            IM_COL32(20, 23, 30, 200));
        ImGui::SetCursorScreenPos(ImVec2(AreaOrigin.x + 10.0f, TracksStartY + 12.0f));
        ImGui::TextDisabled("暂无动画轨道。请在上方点击“+ 添加选中节点轨道”或按 K 插入关键帧。");
    }

    for (size_t ti = 0; ti < Seq.Tracks.size(); ++ti)
    {
        FTransformTrack& Track = Seq.Tracks[ti];
        FSceneNode* TargetNode = World.FindNode(Track.TargetNodeId);
        if (TargetNode)
        {
            Track.CachedNodeName = TargetNode->Name;
        }

        const float RowY = TracksStartY + static_cast<float>(ti) * RowH;
        if (!ImGui::IsRectVisible(ImVec2(AreaOrigin.x, RowY), ImVec2(AreaOrigin.x + TotalW, RowY + RowH)))
        {
            continue;
        }
        const bool bTrackSelected = (SelectedTrackNodeId == Track.TargetNodeId) ||
                                    (InOutSelectedNodeId != 0 && InOutSelectedNodeId == Track.TargetNodeId);
        const ImU32 BgCol = bTrackSelected
            ? IM_COL32(42, 62, 86, 255)
            : ((ti % 2 == 0) ? IM_COL32(26, 30, 38, 255) : IM_COL32(31, 35, 44, 255));

        // Left track header widgets
        DL->AddRectFilled(ImVec2(AreaOrigin.x, RowY), ImVec2(AreaOrigin.x + LeftColW, RowY + RowH - 1.0f), BgCol);
        ImGui::PushID(static_cast<int>(Track.TargetNodeId));
        ImGui::SetCursorScreenPos(ImVec2(AreaOrigin.x + 4.0f, RowY + 4.0f));
        ImGui::Checkbox("##TrEn", &Track.bEnabled);

        ImGui::SameLine(0.0f, 4.0f);
        const char* Badge = TargetNode ? SeqNodeBadge(TargetNode->Type) : "[?]";
        char TrackLabel[128]{};
        std::snprintf(TrackLabel, sizeof(TrackLabel), "%s %s", Badge, Track.CachedNodeName.c_str());
        if (ImGui::Selectable(TrackLabel, bTrackSelected, 0, ImVec2(LeftColW - 86.0f, RowH - 8.0f)))
        {
            SelectedTrackNodeId = Track.TargetNodeId;
            if (TargetNode) InOutSelectedNodeId = TargetNode->Id;
        }

        ImGui::SameLine(0.0f, 2.0f);
        ImGui::SetCursorScreenPos(ImVec2(AreaOrigin.x + LeftColW - 54.0f, RowY + 4.0f));
        if (ImGui::SmallButton("+◆"))
        {
            if (TargetNode)
            {
                SelectedTrackNodeId = Track.TargetNodeId;
                InOutSelectedNodeId = TargetNode->Id;
                SelectedKeyIndex = Track.AddOrUpdateKeyframe(Seq.CurrentTime, TargetNode->Transform, EKeyInterpMode::SmoothStep);
                Res.bSequenceModifiedOrScrubbed = true;
                ShowToast("已插入关键帧: " + TargetNode->Name);
            }
        }
        ImGui::SetCursorScreenPos(ImVec2(AreaOrigin.x + LeftColW - 24.0f, RowY + 4.0f));
        if (ImGui::SmallButton("×"))
        {
            PendingRemoveTrackId = Track.TargetNodeId;
        }
        ImGui::PopID();

        // Right timeline lane background
        const ImU32 LaneBg = bTrackSelected
            ? IM_COL32(28, 38, 52, 255)
            : ((ti % 2 == 0) ? IM_COL32(20, 23, 30, 255) : IM_COL32(24, 27, 35, 255));
        DL->AddRectFilled(ImVec2(TimelineX, RowY), ImVec2(TimelineX + TimelineW, RowY + RowH - 1.0f), LaneBg);

        // Vertical grid lines matching major ticks
        for (float T = 0.0f; T <= SafeDuration + 0.001f; T += MajorStep)
        {
            const float X = TimeToX(T);
            DL->AddLine(ImVec2(X, RowY), ImVec2(X, RowY + RowH), IM_COL32(48, 54, 66, 130), 1.0f);
        }

        // Active span bar between first and last keyframe
        const float MidY = RowY + RowH * 0.5f;
        if (Track.Keyframes.size() >= 2)
        {
            const float X0 = TimeToX(Track.Keyframes.front().Time);
            const float X1 = TimeToX(Track.Keyframes.back().Time);
            DL->AddRectFilled(
                ImVec2(X0, MidY - 3.5f),
                ImVec2(X1, MidY + 3.5f),
                Track.bEnabled ? IM_COL32(68, 128, 188, 130) : IM_COL32(90, 96, 108, 90),
                3.0f);
        }

        // Keyframe diamonds (draw + hit test)
        for (int32 ki = 0; ki < static_cast<int32>(Track.Keyframes.size()); ++ki)
        {
            const FTransformKeyframe& KF = Track.Keyframes[static_cast<size_t>(ki)];
            const ImVec2 Center(TimeToX(KF.Time), MidY);
            const bool bSelected = (SelectedTrackNodeId == Track.TargetNodeId && SelectedKeyIndex == ki);
            const float Dist = std::hypot(MousePos.x - Center.x, MousePos.y - Center.y);
            const bool bHovered = (!bScrubbingRuler && Dist <= 9.0f);

            if (bHovered && bMouseClickedL && !bDraggingKey)
            {
                SelectedTrackNodeId = Track.TargetNodeId;
                SelectedKeyIndex = ki;
                if (TargetNode) InOutSelectedNodeId = TargetNode->Id;
                bDraggingKey = true;
                DragKeyNodeId = Track.TargetNodeId;
                DragKeyIndex = ki;
            }
            if (bHovered && bMouseClickedR)
            {
                SelectedTrackNodeId = Track.TargetNodeId;
                SelectedKeyIndex = ki;
                if (TargetNode) InOutSelectedNodeId = TargetNode->Id;
                ContextMenuNodeId = Track.TargetNodeId;
                ContextMenuKeyIndex = ki;
                bOpenKeyContextMenu = true;
            }

            const float Radius = bSelected ? 7.5f : (bHovered ? 7.0f : 6.0f);
            const ImU32 Fill = SeqKeyColor(KF.InterpMode, bSelected, bHovered);
            const ImU32 Outline = bSelected ? IM_COL32(255, 255, 255, 255) : IM_COL32(18, 22, 28, 230);
            DrawDiamond(DL, Center, Radius, Fill, Outline, bSelected ? 1.8f : 1.2f);
        }
    }

    // Handle active keyframe horizontal dragging
    if (bDraggingKey)
    {
        if (!bMouseDownL)
        {
            bDraggingKey = false;
            DragKeyIndex = -1;
        }
        else if (FTransformTrack* DragTr = Seq.FindTrack(DragKeyNodeId))
        {
            if (DragKeyIndex >= 0 && static_cast<size_t>(DragKeyIndex) < DragTr->Keyframes.size())
            {
                const float NewTime = XToTime(MousePos.x);
                DragTr->Keyframes[static_cast<size_t>(DragKeyIndex)].Time = NewTime;
                DragTr->SortKeyframes();
                DragKeyIndex = FindKeyframeIndexByTime(*DragTr, NewTime);
                SelectedKeyIndex = DragKeyIndex;
                Res.bSequenceModifiedOrScrubbed = true;
            }
            else
            {
                bDraggingKey = false;
            }
        }
        else
        {
            bDraggingKey = false;
        }
    }

    // Playhead vertical red line + triangle handle
    const float PlayheadX = TimeToX(Seq.CurrentTime);
    DL->AddLine(
        ImVec2(PlayheadX, AreaOrigin.y),
        ImVec2(PlayheadX, AreaOrigin.y + ContentH),
        IM_COL32(245, 76, 76, 240), 2.0f);
    ImVec2 HeadPts[3] = {
        ImVec2(PlayheadX - 6.0f, AreaOrigin.y + 1.0f),
        ImVec2(PlayheadX + 6.0f, AreaOrigin.y + 1.0f),
        ImVec2(PlayheadX, AreaOrigin.y + 11.0f)
    };
    DL->AddTriangleFilled(HeadPts[0], HeadPts[1], HeadPts[2], IM_COL32(245, 76, 76, 255));

    // Reserve scroll height
    ImGui::SetCursorScreenPos(ImVec2(AreaOrigin.x, AreaOrigin.y + ContentH));
    ImGui::Dummy(ImVec2(TotalW, 1.0f));

    // Right-click keyframe context menu
    if (bOpenKeyContextMenu)
    {
        bOpenKeyContextMenu = false;
        ImGui::OpenPopup("##SeqKeyCtx");
    }
    if (ImGui::BeginPopup("##SeqKeyCtx"))
    {
        if (FTransformTrack* Tr = Seq.FindTrack(ContextMenuNodeId))
        {
            if (ContextMenuKeyIndex >= 0 && static_cast<size_t>(ContextMenuKeyIndex) < Tr->Keyframes.size())
            {
                FTransformKeyframe& KF = Tr->Keyframes[static_cast<size_t>(ContextMenuKeyIndex)];
                if (ImGui::MenuItem("跳转到此关键帧"))
                {
                    Seq.CurrentTime = KF.Time;
                    Seq.bPlaying = false;
                    Res.bSequenceModifiedOrScrubbed = true;
                }
                if (ImGui::MenuItem("用当前节点覆盖"))
                {
                    if (const FSceneNode* N = World.FindNode(Tr->TargetNodeId))
                    {
                        KF.Position = N->Transform.Position;
                        KF.Rotation = N->Transform.Rotation;
                        KF.Scale = N->Transform.Scale;
                        Res.bSequenceModifiedOrScrubbed = true;
                        ShowToast("已覆盖关键帧");
                    }
                }
                ImGui::Separator();
                if (ImGui::MenuItem("插值: 线性 (Linear)", nullptr, KF.InterpMode == EKeyInterpMode::Linear))
                {
                    KF.InterpMode = EKeyInterpMode::Linear;
                    Res.bSequenceModifiedOrScrubbed = true;
                }
                if (ImGui::MenuItem("插值: 平滑 (SmoothStep)", nullptr, KF.InterpMode == EKeyInterpMode::SmoothStep))
                {
                    KF.InterpMode = EKeyInterpMode::SmoothStep;
                    Res.bSequenceModifiedOrScrubbed = true;
                }
                if (ImGui::MenuItem("插值: 阶跃 (Step)", nullptr, KF.InterpMode == EKeyInterpMode::Step))
                {
                    KF.InterpMode = EKeyInterpMode::Step;
                    Res.bSequenceModifiedOrScrubbed = true;
                }
                ImGui::Separator();
                if (ImGui::MenuItem("删除关键帧"))
                {
                    Tr->RemoveKeyframe(ContextMenuKeyIndex);
                    if (SelectedTrackNodeId == ContextMenuNodeId && SelectedKeyIndex == ContextMenuKeyIndex)
                    {
                        SelectedKeyIndex = -1;
                    }
                    Res.bSequenceModifiedOrScrubbed = true;
                }
            }
        }
        ImGui::EndPopup();
    }

    if (PendingRemoveTrackId != 0)
    {
        Seq.RemoveTrack(PendingRemoveTrackId);
        if (SelectedTrackNodeId == PendingRemoveTrackId)
        {
            SelectedTrackNodeId = 0;
            SelectedKeyIndex = -1;
        }
        ShowToast("已移除轨道");
    }

    ImGui::EndChild();

    // ------------------------------------------------------------------------
    // 3. Bottom Inline Selected Keyframe Inspector
    // ------------------------------------------------------------------------
    if (FTransformTrack* SelTr = Seq.FindTrack(SelectedTrackNodeId))
    {
        if (SelectedKeyIndex >= 0 && static_cast<size_t>(SelectedKeyIndex) < SelTr->Keyframes.size())
        {
            FTransformKeyframe& KF = SelTr->Keyframes[static_cast<size_t>(SelectedKeyIndex)];
            ImGui::Separator();

            ImGui::TextColored(ImVec4(1.0f, 0.86f, 0.32f, 1.0f), "◆ 关键帧 [%s #%d]",
                SelTr->CachedNodeName.c_str(), SelectedKeyIndex);

            ImGui::SameLine();
            ImGui::SetNextItemWidth(72.0f);
            float KFTime = KF.Time;
            if (ImGui::DragFloat("时刻(s)##KFTime", &KFTime, 0.02f, 0.0f, SafeDuration, "%.2f"))
            {
                KFTime = std::clamp(KFTime, 0.0f, SafeDuration);
                KF.Time = KFTime;
                SelTr->SortKeyframes();
                SelectedKeyIndex = FindKeyframeIndexByTime(*SelTr, KFTime);
                Res.bSequenceModifiedOrScrubbed = true;
            }

            if (SelectedKeyIndex >= 0 && static_cast<size_t>(SelectedKeyIndex) < SelTr->Keyframes.size())
            {
                FTransformKeyframe& ActiveKF = SelTr->Keyframes[static_cast<size_t>(SelectedKeyIndex)];

                ImGui::SameLine();
                ImGui::SetNextItemWidth(135.0f);
                int ModeIdx = static_cast<int>(ActiveKF.InterpMode);
                const char* ModeItems[] = { "线性 (Linear)", "平滑 (SmoothStep)", "阶跃 (Step)" };
                if (ImGui::Combo("插值##KFInterp", &ModeIdx, ModeItems, 3))
                {
                    ActiveKF.InterpMode = static_cast<EKeyInterpMode>(ModeIdx);
                    Res.bSequenceModifiedOrScrubbed = true;
                }

                ImGui::SameLine();
                if (ImGui::SmallButton("跳转##KFJump"))
                {
                    Seq.CurrentTime = ActiveKF.Time;
                    Seq.bPlaying = false;
                    Res.bSequenceModifiedOrScrubbed = true;
                }
                ImGui::SameLine();
                if (ImGui::SmallButton("从节点覆盖##KFOverwrite"))
                {
                    if (const FSceneNode* N = World.FindNode(SelTr->TargetNodeId))
                    {
                        ActiveKF.Position = N->Transform.Position;
                        ActiveKF.Rotation = N->Transform.Rotation;
                        ActiveKF.Scale = N->Transform.Scale;
                        Res.bSequenceModifiedOrScrubbed = true;
                    }
                }
                ImGui::SameLine();
                ImGui::PushStyleColor(ImGuiCol_Button, ImVec4(0.65f, 0.18f, 0.18f, 0.90f));
                if (ImGui::SmallButton("删除关键帧##KFDel"))
                {
                    SelTr->RemoveKeyframe(SelectedKeyIndex);
                    SelectedKeyIndex = -1;
                    Res.bSequenceModifiedOrScrubbed = true;
                }
                ImGui::PopStyleColor();

                if (SelectedKeyIndex >= 0 && static_cast<size_t>(SelectedKeyIndex) < SelTr->Keyframes.size())
                {
                    FTransformKeyframe& EditKF = SelTr->Keyframes[static_cast<size_t>(SelectedKeyIndex)];
                    const float HalfW = std::max(140.0f, (ImGui::GetContentRegionAvail().x - 140.0f) * 0.33f);

                    ImGui::SetNextItemWidth(HalfW);
                    float Pos[3] = { EditKF.Position.X, EditKF.Position.Y, EditKF.Position.Z };
                    if (ImGui::DragFloat3("位置##KFPos", Pos, 2.5f))
                    {
                        EditKF.Position = FVector(Pos[0], Pos[1], Pos[2]);
                        Res.bSequenceModifiedOrScrubbed = true;
                    }

                    ImGui::SameLine();
                    ImGui::SetNextItemWidth(HalfW);
                    float Rot[3] = { EditKF.Rotation.Pitch, EditKF.Rotation.Yaw, EditKF.Rotation.Roll };
                    if (ImGui::DragFloat3("旋转##KFRot", Rot, 0.5f, -180.0f, 180.0f))
                    {
                        EditKF.Rotation = FRotator(std::clamp(Rot[0], -89.0f, 89.0f), Rot[1], Rot[2]);
                        Res.bSequenceModifiedOrScrubbed = true;
                    }

                    ImGui::SameLine();
                    ImGui::SetNextItemWidth(HalfW);
                    float Scl[3] = { EditKF.Scale.X, EditKF.Scale.Y, EditKF.Scale.Z };
                    if (ImGui::DragFloat3("缩放##KFScl", Scl, 0.02f, 0.01f, 100.0f))
                    {
                        EditKF.Scale = FVector(std::max(0.01f, Scl[0]), std::max(0.01f, Scl[1]), std::max(0.01f, Scl[2]));
                        Res.bSequenceModifiedOrScrubbed = true;
                    }
                }
            }
        }
    }

    ImGui::End();
    return Res;
}
