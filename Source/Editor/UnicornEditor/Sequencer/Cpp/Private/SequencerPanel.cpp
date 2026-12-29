#include "SequencerPanel.h"
#include "Engine.h"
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
        const float Candidates[] = { 0.25f, 0.5f, 1.0f, 2.0f, 5.0f, 10.0f, 15.0f, 30.0f, 60.0f, 120.0f };
        for (float Step : Candidates)
        {
            if ((Step / std::max(0.1f, Duration)) * TimelineWidth >= MinPxPerTick)
            {
                return Step;
            }
        }
        return 120.0f;
    }

    void FormatTimeMMSS(float Seconds, char* OutBuf, size_t BufSize, bool bIncludeTenths)
    {
        const float Clamped = std::max(0.0f, Seconds);
        const int TotalSec = static_cast<int>(Clamped);
        const int Min = TotalSec / 60;
        const int Sec = TotalSec % 60;
        if (bIncludeTenths)
        {
            const int Tenths = static_cast<int>((Clamped - static_cast<float>(TotalSec)) * 10.0f) % 10;
            std::snprintf(OutBuf, BufSize, "%02d:%02d.%d", Min, Sec, Tenths);
        }
        else
        {
            std::snprintf(OutBuf, BufSize, "%d:%02d", Min, Sec);
        }
    }

    ImU32 SkelSectionColor(uint32 ClipIndex, bool bSelected, bool bEnabled)
    {
        if (!bEnabled) return IM_COL32(76, 82, 92, 180);
        static const ImU32 Palette[6] = {
            IM_COL32(52, 134, 178, 225),
            IM_COL32(62, 156, 108, 225),
            IM_COL32(182, 118, 52, 225),
            IM_COL32(138, 96, 186, 225),
            IM_COL32(178, 86, 112, 225),
            IM_COL32(92, 148, 170, 225)
        };
        const ImU32 Base = Palette[ClipIndex % 6];
        if (!bSelected) return Base;
        return IM_COL32(
            std::min(255u, ((Base >> IM_COL32_R_SHIFT) & 0xFFu) + 38u),
            std::min(255u, ((Base >> IM_COL32_G_SHIFT) & 0xFFu) + 38u),
            std::min(255u, ((Base >> IM_COL32_B_SHIFT) & 0xFFu) + 38u),
            248);
    }

    FString ResolveSkelClipName(const FSceneNode* Node, uint32 ClipIndex)
    {
        if (Node && Node->SkelMesh && Node->SkelMesh->HasSkeleton())
        {
            const auto& Clips = Node->SkelMesh->RenderData.Skeleton.Clips;
            if (ClipIndex < Clips.size() && !Clips[ClipIndex].Name.empty())
            {
                return Clips[ClipIndex].Name;
            }
        }
        return "Clip #" + std::to_string(ClipIndex);
    }

    uint32 GetSkelClipCount(const FSceneNode* Node)
    {
        if (Node && Node->SkelMesh && Node->SkelMesh->HasSkeleton())
        {
            return std::max<uint32>(1u, Node->SkelMesh->RenderData.Skeleton.GetClipCount());
        }
        return 3u;
    }

    void PopulateDefaultSkelSections(FSkeletalAnimTrack& Tr, const FSceneNode* Node, float SeqDuration)
    {
        const uint32 ClipCount = GetSkelClipCount(Node);
        if (ClipCount >= 3)
        {
            Tr.AddSection({ 0.0f, std::min(SeqDuration, 3.5f), 0u, 1.0f, true, 0.0f });
            if (SeqDuration > 3.2f)
                Tr.AddSection({ 3.0f, std::min(SeqDuration, 6.8f), 1u, 1.0f, true, 0.0f });
            if (SeqDuration > 6.5f)
                Tr.AddSection({ 6.3f, SeqDuration, 2u, 1.0f, true, 0.0f });
        }
        else if (ClipCount == 2)
        {
            const float Mid = SeqDuration * 0.5f;
            Tr.AddSection({ 0.0f, std::min(SeqDuration, Mid + 0.3f), 0u, 1.0f, true, 0.0f });
            Tr.AddSection({ std::max(0.0f, Mid - 0.3f), SeqDuration, 1u, 1.0f, true, 0.0f });
        }
        else
        {
            Tr.AddSection({ 0.0f, SeqDuration, 0u, 1.0f, true, 0.0f });
        }
    }
}

FSequencerPanelResult SSequencerPanel::Draw(
    UWorld& World,
    uint64& InOutSelectedNodeId,
    float DeltaSec,
    const FSceneBgmStatus* BgmStatus)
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

    World.EnsureAnimationSequenceList();
    const FString DefaultSeqPath = FPaths::ContentDir() + "/Engine/Sequences/Default.useq";

    auto ShowToast = [&](const FString& Msg)
    {
        StatusToast = Msg;
        StatusToastTimer = 3.0f;
    };

    // ------------------------------------------------------------------------
    // 0. Multi-Sequence Switcher Bar (switch active sequence & linked BGM)
    // ------------------------------------------------------------------------
    {
        ImGui::AlignTextToFramePadding();
        ImGui::TextColored(ImVec4(0.68f, 0.86f, 1.0f, 1.0f), "序列");
        ImGui::SameLine();

        auto FormatSeqLabel = [](const FAnimationSequence& S, int32 Idx) -> FString
        {
            char TBuf[24]{};
            FormatTimeMMSS(S.Duration, TBuf, sizeof(TBuf), false);
            FString Label = "[" + std::to_string(Idx + 1) + "] " + S.Name + " (" + TBuf + ")";
            if (!S.BgmRelativePath.empty())
            {
                Label += " [BGM]";
            }
            return Label;
        };

        const FString ActiveLabel = FormatSeqLabel(World.AnimationSequence, World.ActiveSequenceIndex);
        ImGui::SetNextItemWidth(300.0f);
        if (ImGui::BeginCombo("##ActiveSeqCombo", ActiveLabel.c_str()))
        {
            for (int32 si = 0; si < static_cast<int32>(World.AnimationSequences.size()); ++si)
            {
                const bool bSelected = (si == World.ActiveSequenceIndex);
                const FString ItemLabel = FormatSeqLabel(World.AnimationSequences[static_cast<size_t>(si)], si) + "##SeqItem" + std::to_string(si);
                if (ImGui::Selectable(ItemLabel.c_str(), bSelected))
                {
                    if (si != World.ActiveSequenceIndex)
                    {
                        World.SetActiveAnimationSequence(si, /*bResetTime=*/true);
                        SelectedTrackNodeId = 0;
                        SelectedKeyIndex = -1;
                        SelectedSkelTrackNodeId = 0;
                        SelectedSectionIndex = -1;
                        Res.bActiveSequenceChanged = true;
                        Res.bSequenceModifiedOrScrubbed = true;
                        ShowToast("已切换动画序列: " + World.AnimationSequence.Name);
                    }
                }
                if (bSelected)
                {
                    ImGui::SetItemDefaultFocus();
                }
            }
            ImGui::EndCombo();
        }

        ImGui::SameLine();
        if (ImGui::SmallButton("+ 新建序列##SeqNew"))
        {
            FAnimationSequence NewSeq;
            NewSeq.Name = "新序列 " + std::to_string(World.AnimationSequences.size() + 1);
            NewSeq.Duration = 10.0f;
            NewSeq.bLoop = true;
            NewSeq.bPlaying = false;
            if (FSceneNode* SelNode = World.FindNode(InOutSelectedNodeId))
            {
                if (SelNode->Type == ESceneNodeType::SkeletalMesh)
                {
                    FSkeletalAnimTrack* SkTr = NewSeq.FindOrAddSkeletalTrack(SelNode->Id, SelNode->Name);
                    if (SkTr)
                    {
                        PopulateDefaultSkelSections(*SkTr, SelNode, NewSeq.Duration);
                    }
                }
            }
            World.AddAnimationSequence(NewSeq, /*bActivate=*/true);
            SelectedTrackNodeId = 0;
            SelectedKeyIndex = -1;
            SelectedSkelTrackNodeId = 0;
            SelectedSectionIndex = -1;
            Res.bActiveSequenceChanged = true;
            Res.bSequenceModifiedOrScrubbed = true;
            ShowToast("已新建动画序列: " + NewSeq.Name);
        }

        ImGui::SameLine();
        const bool bCanDelete = (World.AnimationSequences.size() > 1);
        ImGui::BeginDisabled(!bCanDelete);
        if (ImGui::SmallButton("删除##SeqDel"))
        {
            const FString RemovedName = World.AnimationSequence.Name;
            if (World.RemoveAnimationSequence(World.ActiveSequenceIndex))
            {
                SelectedTrackNodeId = 0;
                SelectedKeyIndex = -1;
                SelectedSkelTrackNodeId = 0;
                SelectedSectionIndex = -1;
                Res.bActiveSequenceChanged = true;
                Res.bSequenceModifiedOrScrubbed = true;
                ShowToast("已删除动画序列: " + RemovedName);
            }
        }
        ImGui::EndDisabled();

        ImGui::SameLine();
        ImGui::TextDisabled("共 %zu 个", World.AnimationSequences.size());
        ImGui::Separator();
    }

    FAnimationSequence& Seq = World.AnimationSequence;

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
    if (ImGui::DragFloat("时长(s)##SeqDur", &Seq.Duration, 0.1f, 0.5f, 600.0f, "%.1f"))
    {
        Seq.Duration = std::clamp(Seq.Duration, 0.5f, 600.0f);
        Seq.CurrentTime = std::clamp(Seq.CurrentTime, 0.0f, Seq.Duration);
        Res.bSequenceModifiedOrScrubbed = true;
    }

    ImGui::SameLine();
    {
        char CurBuf[24]{};
        char DurBuf[24]{};
        FormatTimeMMSS(Seq.CurrentTime, CurBuf, sizeof(CurBuf), true);
        FormatTimeMMSS(Seq.Duration, DurBuf, sizeof(DurBuf), true);
        ImGui::TextColored(ImVec4(0.86f, 0.92f, 1.0f, 1.0f), "%s / %s", CurBuf, DurBuf);
    }

    if (BgmStatus && BgmStatus->bHasBgm)
    {
        ImGui::SameLine();
        if (BgmStatus->bReady)
        {
            char ACur[24]{};
            char ADur[24]{};
            FormatTimeMMSS(BgmStatus->CurrentTimeSec, ACur, sizeof(ACur), true);
            FormatTimeMMSS(BgmStatus->DurationSec, ADur, sizeof(ADur), true);
            ImGui::TextColored(
                BgmStatus->bPlaying ? ImVec4(0.32f, 0.88f, 0.96f, 1.0f) : ImVec4(0.75f, 0.78f, 0.84f, 1.0f),
                "| [BGM] %s %s / %s", BgmStatus->TrackName.c_str(), ACur, ADur);
        }
        else
        {
            ImGui::TextColored(ImVec4(0.95f, 0.82f, 0.36f, 1.0f), "| [BGM] %s (解码中...)", BgmStatus->TrackName.c_str());
        }
    }

    ImGui::SameLine();
    ImGui::SetNextItemWidth(58.0f);
    ImGui::DragFloat("倍速##SeqRate", &Seq.PlaybackRate, 0.05f, 0.1f, 4.0f, "%.2fx");

    ImGui::SameLine();
    if (ImGui::SmallButton(LOCTEXT("Seq_AddTrack", "+ 添加选中节点轨道").ToString().c_str()))
    {
        if (FSceneNode* SelNode = World.FindNode(InOutSelectedNodeId))
        {
            if (SelNode->Type == ESceneNodeType::SkeletalMesh && !Seq.FindSkeletalTrack(SelNode->Id))
            {
                FSkeletalAnimTrack* SkTr = Seq.FindOrAddSkeletalTrack(SelNode->Id, SelNode->Name);
                SelNode->SkelAnimMode = ESkeletalAnimMode::Sequencer;
                SelectedSkelTrackNodeId = SelNode->Id;
                SelectedTrackNodeId = 0;
                SelectedKeyIndex = -1;
                if (SkTr && SkTr->Sections.empty())
                {
                    PopulateDefaultSkelSections(*SkTr, SelNode, Seq.Duration);
                    SelectedSectionIndex = 0;
                    Res.bSequenceModifiedOrScrubbed = true;
                }
                ShowToast("已添加骨骼动画轨道: " + SelNode->Name);
            }
            else if (SelNode->Type != ESceneNodeType::PostProcessAndGI && SelNode->Type != ESceneNodeType::SkyAtmosphere)
            {
                FTransformTrack* Tr = Seq.FindOrAddTrack(SelNode->Id, SelNode->Name);
                SelectedTrackNodeId = SelNode->Id;
                SelectedSkelTrackNodeId = 0;
                SelectedSectionIndex = -1;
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
    if (ImGui::SmallButton("+ 添加骨骼轨道"))
    {
        FSceneNode* SkNode = World.FindNode(InOutSelectedNodeId);
        if (!SkNode || SkNode->Type != ESceneNodeType::SkeletalMesh)
        {
            SkNode = nullptr;
            for (const auto& N : World.Nodes)
            {
                if (N && N->Type == ESceneNodeType::SkeletalMesh) { SkNode = N.get(); break; }
            }
        }
        if (SkNode)
        {
            FSkeletalAnimTrack* SkTr = Seq.FindOrAddSkeletalTrack(SkNode->Id, SkNode->Name);
            SkNode->SkelAnimMode = ESkeletalAnimMode::Sequencer;
            InOutSelectedNodeId = SkNode->Id;
            SelectedSkelTrackNodeId = SkNode->Id;
            SelectedTrackNodeId = 0;
            SelectedKeyIndex = -1;
            if (SkTr && SkTr->Sections.empty())
            {
                PopulateDefaultSkelSections(*SkTr, SkNode, Seq.Duration);
                SelectedSectionIndex = 0;
            }
            Res.bSequenceModifiedOrScrubbed = true;
            ShowToast("已绑定骨骼轨道: " + SkNode->Name);
        }
        else
        {
            ShowToast("当前场景无骨骼网格节点");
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
    ImGui::TextDisabled("| 轨道: %zu (骨骼: %zu)", Seq.Tracks.size(), Seq.SkeletalTracks.size());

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
    const bool bHasSelectedSection = [&]()
    {
        if (const FSkeletalAnimTrack* T = Seq.FindSkeletalTrack(SelectedSkelTrackNodeId))
        {
            return SelectedSectionIndex >= 0 && static_cast<size_t>(SelectedSectionIndex) < T->Sections.size();
        }
        return false;
    }();
    const float InspectorH = (bHasSelectedKey || bHasSelectedSection) ? 62.0f : 0.0f;
    const float AvailH = std::max(80.0f, ImGui::GetContentRegionAvail().y - InspectorH);
    const float LeftColW = 240.0f;
    const float RulerH = 26.0f;
    const float AudioRowH = 38.0f;
    const float RowH = 28.0f;
    const float SkelRowH = 34.0f;
    const float SafeDuration = std::max(0.1f, Seq.Duration);
    const bool bShowAudioTrack = (BgmStatus && BgmStatus->bHasBgm);

    ImGui::BeginChild("##SeqScrollArea", ImVec2(0.0f, AvailH), false, ImGuiWindowFlags_HorizontalScrollbar);

    const ImVec2 AreaOrigin = ImGui::GetCursorScreenPos();
    const float TotalW = std::max(460.0f, ImGui::GetContentRegionAvail().x);
    const float TimelineW = std::max(200.0f, TotalW - LeftColW - 12.0f);
    const float TimelineX = AreaOrigin.x + LeftColW + 6.0f;
    const float TotalRowsH = (bShowAudioTrack ? AudioRowH : 0.0f) +
                             static_cast<float>(Seq.SkeletalTracks.size()) * SkelRowH +
                             static_cast<float>(Seq.Tracks.size()) * RowH;
    const float ContentH = std::max(AvailH - 6.0f, RulerH + std::max(RowH, TotalRowsH) + 8.0f);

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
        if (bMajor && X < TimelineX + TimelineW - 24.0f)
        {
            char TickLabel[32]{};
            if (SafeDuration >= 60.0f)
                FormatTimeMMSS(T, TickLabel, sizeof(TickLabel), false);
            else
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

    // Track rows (Skeletal Animation Tracks first, then Transform Tracks)
    uint64 PendingRemoveTrackId = 0;
    uint64 PendingRemoveSkelTrackId = 0;
    float CurY = AreaOrigin.y + RulerH;

    // 2.0 Audio BGM Waveform Track (shows real decoded PCM peaks & live playback progress!)
    if (bShowAudioTrack)
    {
        const float RowY = CurY;
        CurY += AudioRowH;

        DL->AddRectFilled(
            ImVec2(AreaOrigin.x, RowY),
            ImVec2(AreaOrigin.x + LeftColW, RowY + AudioRowH - 1.0f),
            IM_COL32(22, 42, 52, 255));
        char AudioTitle[128]{};
        std::snprintf(AudioTitle, sizeof(AudioTitle), "[音] %s", BgmStatus->TrackName.c_str());
        DL->AddText(ImVec2(AreaOrigin.x + 8.0f, RowY + 4.0f), IM_COL32(126, 232, 250, 255), AudioTitle);
        char AudioSub[64]{};
        if (BgmStatus->bReady)
        {
            char ACur[24]{};
            char ADur[24]{};
            FormatTimeMMSS(BgmStatus->CurrentTimeSec, ACur, sizeof(ACur), false);
            FormatTimeMMSS(BgmStatus->DurationSec, ADur, sizeof(ADur), false);
            std::snprintf(AudioSub, sizeof(AudioSub), "%s / %s %s",
                ACur, ADur, BgmStatus->bPlaying ? "(播放中)" : "(已暂停)");
        }
        else
        {
            std::snprintf(AudioSub, sizeof(AudioSub), "后台解码中...");
        }
        DL->AddText(ImVec2(AreaOrigin.x + 8.0f, RowY + 20.0f), IM_COL32(170, 205, 218, 220), AudioSub);

        // Timeline audio lane background
        DL->AddRectFilled(
            ImVec2(TimelineX, RowY),
            ImVec2(TimelineX + TimelineW, RowY + AudioRowH - 1.0f),
            IM_COL32(15, 24, 30, 255));
        for (float T = 0.0f; T <= SafeDuration + 0.001f; T += MajorStep)
        {
            const float X = TimeToX(T);
            DL->AddLine(ImVec2(X, RowY), ImVec2(X, RowY + AudioRowH), IM_COL32(42, 62, 74, 140), 1.0f);
        }

        const float BgmDur = (BgmStatus->bReady && BgmStatus->DurationSec > 0.1f)
            ? BgmStatus->DurationSec
            : SafeDuration;
        const float AX0 = TimeToX(0.0f);
        const float AX1 = std::max(AX0 + 8.0f, TimeToX(std::min(BgmDur, SafeDuration)));
        const float AY0 = RowY + 3.0f;
        const float AY1 = RowY + AudioRowH - 4.0f;
        const float AMidY = 0.5f * (AY0 + AY1);
        const float AHalfH = std::max(4.0f, 0.5f * (AY1 - AY0) - 2.0f);
        DL->AddRectFilled(ImVec2(AX0, AY0), ImVec2(AX1, AY1), IM_COL32(22, 68, 84, 210), 4.0f);
        DL->AddRect(ImVec2(AX0, AY0), ImVec2(AX1, AY1), IM_COL32(84, 204, 228, 185), 4.0f, 0, 1.1f);

        // Played highlight tint
        const float AudioCurX = BgmStatus->bReady ? TimeToX(BgmStatus->CurrentTimeSec) : AX0;
        if (AudioCurX > AX0 + 1.0f)
        {
            DL->AddRectFilled(
                ImVec2(AX0, AY0),
                ImVec2(std::min(AudioCurX, AX1), AY1),
                IM_COL32(48, 186, 206, 78), 4.0f);
        }

        // Draw 512-bin real PCM waveform envelope
        if (BgmStatus->bReady && BgmStatus->WaveformPeaks && !BgmStatus->WaveformPeaks->empty())
        {
            const auto& Peaks = *BgmStatus->WaveformPeaks;
            const size_t N = Peaks.size();
            const float SpanW = std::max(1.0f, AX1 - AX0);
            const float StepPx = std::max(2.0f, SpanW / static_cast<float>(N));
            for (float px = 0.0f; px < SpanW; px += StepPx)
            {
                const size_t Bin = std::min(N - 1u, static_cast<size_t>((px / SpanW) * static_cast<float>(N)));
                const float Amp = Peaks[Bin] * AHalfH;
                const float X = AX0 + px;
                const ImU32 BarCol = (X <= AudioCurX)
                    ? IM_COL32(102, 240, 255, 235)
                    : IM_COL32(72, 168, 192, 175);
                DL->AddLine(ImVec2(X, AMidY - Amp), ImVec2(X, AMidY + Amp), BarCol, 1.3f);
            }
        }

        // Live audio progress indicator line
        if (BgmStatus->bReady)
        {
            DL->AddLine(ImVec2(AudioCurX, AY0), ImVec2(AudioCurX, AY1), IM_COL32(255, 224, 96, 255), 2.0f);
        }

        // Click/drag anywhere on the audio track lane to seek both BGM & sequence together!
        ImGui::SetCursorScreenPos(ImVec2(TimelineX, RowY));
        ImGui::InvisibleButton("##SeqAudioScrub", ImVec2(TimelineW, AudioRowH));
        if (ImGui::IsItemActive() || (ImGui::IsItemHovered() && bMouseClickedL))
        {
            bScrubbingRuler = true;
            Seq.CurrentTime = XToTime(MousePos.x);
            Res.bSequenceModifiedOrScrubbed = true;
        }
    }

    if (Seq.Tracks.empty() && Seq.SkeletalTracks.empty())
    {
        DL->AddRectFilled(
            ImVec2(TimelineX, CurY),
            ImVec2(TimelineX + TimelineW, CurY + RowH * 2.0f),
            IM_COL32(20, 23, 30, 200));
        ImGui::SetCursorScreenPos(ImVec2(AreaOrigin.x + 10.0f, CurY + 12.0f));
        ImGui::TextDisabled("暂无动画轨道。请在上方点击“+ 添加选中节点轨道”/“+ 添加骨骼轨道”或按 K 插入关键帧。");
    }

    // 2A. Skeletal Animation Clip Tracks
    for (size_t sti = 0; sti < Seq.SkeletalTracks.size(); ++sti)
    {
        FSkeletalAnimTrack& SkTr = Seq.SkeletalTracks[sti];
        FSceneNode* TargetNode = World.FindNode(SkTr.TargetNodeId);
        if (TargetNode)
        {
            SkTr.CachedNodeName = TargetNode->Name;
        }
        const float RowY = CurY;
        CurY += SkelRowH;

        const bool bTrackSel = (SelectedSkelTrackNodeId == SkTr.TargetNodeId) ||
                               (InOutSelectedNodeId != 0 && InOutSelectedNodeId == SkTr.TargetNodeId);
        const ImU32 BgCol = bTrackSel ? IM_COL32(36, 56, 78, 255) : IM_COL32(28, 34, 44, 255);

        DL->AddRectFilled(ImVec2(AreaOrigin.x, RowY), ImVec2(AreaOrigin.x + LeftColW, RowY + SkelRowH - 1.0f), BgCol);
        ImGui::PushID(static_cast<int>(SkTr.TargetNodeId) + 90000);
        ImGui::SetCursorScreenPos(ImVec2(AreaOrigin.x + 4.0f, RowY + 7.0f));
        if (ImGui::Checkbox("##SkTrEn", &SkTr.bEnabled))
        {
            Res.bSequenceModifiedOrScrubbed = true;
        }

        ImGui::SameLine(0.0f, 4.0f);
        char SkLabel[128]{};
        std::snprintf(SkLabel, sizeof(SkLabel), "[骨] %s", SkTr.CachedNodeName.c_str());
        if (ImGui::Selectable(SkLabel, bTrackSel, 0, ImVec2(LeftColW - 102.0f, SkelRowH - 14.0f)))
        {
            SelectedSkelTrackNodeId = SkTr.TargetNodeId;
            SelectedTrackNodeId = 0;
            SelectedKeyIndex = -1;
            if (TargetNode) InOutSelectedNodeId = TargetNode->Id;
        }

        ImGui::SetCursorScreenPos(ImVec2(AreaOrigin.x + LeftColW - 68.0f, RowY + 7.0f));
        if (ImGui::SmallButton("+片段"))
        {
            FSkeletalAnimSection NewSec;
            NewSec.StartTime = std::clamp(Seq.CurrentTime, 0.0f, std::max(0.0f, SafeDuration - 0.5f));
            NewSec.EndTime = std::min(SafeDuration, NewSec.StartTime + 3.0f);
            NewSec.ClipIndex = static_cast<uint32>(SkTr.Sections.size()) % GetSkelClipCount(TargetNode);
            SelectedSkelTrackNodeId = SkTr.TargetNodeId;
            SelectedTrackNodeId = 0;
            SelectedKeyIndex = -1;
            SelectedSectionIndex = SkTr.AddSection(NewSec);
            if (TargetNode) TargetNode->SkelAnimMode = ESkeletalAnimMode::Sequencer;
            Res.bSequenceModifiedOrScrubbed = true;
            ShowToast("已添加骨骼动画片段");
        }
        ImGui::SetCursorScreenPos(ImVec2(AreaOrigin.x + LeftColW - 24.0f, RowY + 7.0f));
        if (ImGui::SmallButton("×"))
        {
            PendingRemoveSkelTrackId = SkTr.TargetNodeId;
        }
        ImGui::PopID();

        // Lane background & grid
        DL->AddRectFilled(
            ImVec2(TimelineX, RowY),
            ImVec2(TimelineX + TimelineW, RowY + SkelRowH - 1.0f),
            bTrackSel ? IM_COL32(26, 36, 48, 255) : IM_COL32(19, 24, 32, 255));
        for (float T = 0.0f; T <= SafeDuration + 0.001f; T += MajorStep)
        {
            const float X = TimeToX(T);
            DL->AddLine(ImVec2(X, RowY), ImVec2(X, RowY + SkelRowH), IM_COL32(48, 56, 70, 130), 1.0f);
        }

        // Draw clip sections
        for (int32 si = 0; si < static_cast<int32>(SkTr.Sections.size()); ++si)
        {
            const FSkeletalAnimSection& Sec = SkTr.Sections[static_cast<size_t>(si)];
            const float X0 = TimeToX(Sec.StartTime);
            const float X1 = std::max(X0 + 8.0f, TimeToX(Sec.EndTime));
            const float Y0 = RowY + 4.0f;
            const float Y1 = RowY + SkelRowH - 5.0f;
            const bool bSecSelected = (SelectedSkelTrackNodeId == SkTr.TargetNodeId && SelectedSectionIndex == si);
            const bool bHovered = !bScrubbingRuler &&
                MousePos.x >= X0 && MousePos.x <= X1 &&
                MousePos.y >= Y0 && MousePos.y <= Y1;

            const ImU32 FillCol = SkelSectionColor(Sec.ClipIndex, bSecSelected || bHovered, SkTr.bEnabled);
            const ImU32 BorderCol = bSecSelected ? IM_COL32(255, 224, 72, 255) : IM_COL32(220, 232, 245, 165);
            DL->AddRectFilled(ImVec2(X0, Y0), ImVec2(X1, Y1), FillCol, 4.0f);
            DL->AddRect(ImVec2(X0, Y0), ImVec2(X1, Y1), BorderCol, 4.0f, 0, bSecSelected ? 2.0f : 1.0f);

            // Resize grip indicators
            DL->AddRectFilled(ImVec2(X0 + 1.0f, Y0 + 4.0f), ImVec2(X0 + 3.5f, Y1 - 4.0f), IM_COL32(255, 255, 255, 120), 1.0f);
            DL->AddRectFilled(ImVec2(X1 - 3.5f, Y0 + 4.0f), ImVec2(X1 - 1.0f, Y1 - 4.0f), IM_COL32(255, 255, 255, 120), 1.0f);

            const FString ClipName = ResolveSkelClipName(TargetNode, Sec.ClipIndex);
            DL->PushClipRect(ImVec2(X0 + 5.0f, Y0), ImVec2(X1 - 5.0f, Y1), true);
            DL->AddText(ImVec2(X0 + 6.0f, Y0 + 4.0f), IM_COL32(248, 250, 255, 255), ClipName.c_str());
            DL->PopClipRect();

            if (bHovered && bMouseClickedL && SectionDragMode == ESectionDragMode::None && !bDraggingKey)
            {
                SelectedSkelTrackNodeId = SkTr.TargetNodeId;
                SelectedSectionIndex = si;
                SelectedTrackNodeId = 0;
                SelectedKeyIndex = -1;
                if (TargetNode)
                {
                    InOutSelectedNodeId = TargetNode->Id;
                    TargetNode->SkelAnimMode = ESkeletalAnimMode::Sequencer;
                }
                DragSectionNodeId = SkTr.TargetNodeId;
                DragSectionIndex = si;
                DragStartMouseX = MousePos.x;
                DragOrigStart = Sec.StartTime;
                DragOrigEnd = Sec.EndTime;
                if (MousePos.x <= X0 + 7.0f)
                    SectionDragMode = ESectionDragMode::ResizeLeft;
                else if (MousePos.x >= X1 - 7.0f)
                    SectionDragMode = ESectionDragMode::ResizeRight;
                else
                    SectionDragMode = ESectionDragMode::Move;
            }
            if (bHovered && bMouseClickedR)
            {
                SelectedSkelTrackNodeId = SkTr.TargetNodeId;
                SelectedSectionIndex = si;
                SelectedTrackNodeId = 0;
                SelectedKeyIndex = -1;
                ContextMenuSecNodeId = SkTr.TargetNodeId;
                ContextMenuSecIndex = si;
                bOpenSecContextMenu = true;
            }
        }

        // Draw cross-fade overlap highlights
        for (size_t a = 0; a < SkTr.Sections.size(); ++a)
        {
            for (size_t b = a + 1; b < SkTr.Sections.size(); ++b)
            {
                const float OvStart = std::max(SkTr.Sections[a].StartTime, SkTr.Sections[b].StartTime);
                const float OvEnd   = std::min(SkTr.Sections[a].EndTime,   SkTr.Sections[b].EndTime);
                if (OvEnd > OvStart + 0.01f)
                {
                    const float OX0 = TimeToX(OvStart);
                    const float OX1 = TimeToX(OvEnd);
                    DL->AddRectFilled(
                        ImVec2(OX0, RowY + 4.0f),
                        ImVec2(OX1, RowY + SkelRowH - 5.0f),
                        IM_COL32(255, 224, 96, 68), 2.0f);
                    DL->AddLine(
                        ImVec2(OX0, RowY + SkelRowH - 5.0f),
                        ImVec2(OX1, RowY + 4.0f),
                        IM_COL32(255, 232, 128, 220), 1.6f);
                    DL->AddLine(
                        ImVec2(OX0, RowY + 4.0f),
                        ImVec2(OX1, RowY + SkelRowH - 5.0f),
                        IM_COL32(255, 232, 128, 130), 1.0f);
                }
            }
        }
    }

    // 2B. Transform Keyframe Tracks
    const float TracksStartY = CurY;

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

    // Handle active skeletal section drag/resize
    if (SectionDragMode != ESectionDragMode::None)
    {
        if (!bMouseDownL)
        {
            if (FSkeletalAnimTrack* DragTr = Seq.FindSkeletalTrack(DragSectionNodeId))
            {
                DragTr->SortSections();
            }
            SectionDragMode = ESectionDragMode::None;
            DragSectionIndex = -1;
        }
        else if (FSkeletalAnimTrack* DragTr = Seq.FindSkeletalTrack(DragSectionNodeId))
        {
            if (DragSectionIndex >= 0 && static_cast<size_t>(DragSectionIndex) < DragTr->Sections.size())
            {
                FSkeletalAnimSection& Sec = DragTr->Sections[static_cast<size_t>(DragSectionIndex)];
                const float DeltaTime = ((MousePos.x - DragStartMouseX) / std::max(TimelineW, 1.0f)) * SafeDuration;
                const float MinLen = 0.15f;
                if (SectionDragMode == ESectionDragMode::Move)
                {
                    const float Len = std::max(MinLen, DragOrigEnd - DragOrigStart);
                    Sec.StartTime = std::clamp(DragOrigStart + DeltaTime, 0.0f, std::max(0.0f, SafeDuration - Len));
                    Sec.EndTime = Sec.StartTime + Len;
                }
                else if (SectionDragMode == ESectionDragMode::ResizeLeft)
                {
                    Sec.StartTime = std::clamp(DragOrigStart + DeltaTime, 0.0f, DragOrigEnd - MinLen);
                }
                else if (SectionDragMode == ESectionDragMode::ResizeRight)
                {
                    Sec.EndTime = std::clamp(DragOrigEnd + DeltaTime, DragOrigStart + MinLen, SafeDuration);
                }
                Res.bSequenceModifiedOrScrubbed = true;
            }
            else
            {
                SectionDragMode = ESectionDragMode::None;
            }
        }
        else
        {
            SectionDragMode = ESectionDragMode::None;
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

    // Playhead vertical red line + triangle handle (clamped strictly inside visible scroll child!)
    const float PlayheadX = TimeToX(Seq.CurrentTime);
    const float PlayheadBottomY = std::min(
        AreaOrigin.y + ContentH,
        ImGui::GetWindowPos().y + ImGui::GetWindowHeight() - 2.0f);
    DL->PushClipRect(
        ImVec2(TimelineX - 8.0f, ImGui::GetWindowPos().y),
        ImVec2(TimelineX + TimelineW + 8.0f, ImGui::GetWindowPos().y + ImGui::GetWindowHeight()),
        true);
    DL->AddLine(
        ImVec2(PlayheadX, AreaOrigin.y),
        ImVec2(PlayheadX, PlayheadBottomY),
        IM_COL32(245, 76, 76, 240), 2.0f);
    ImVec2 HeadPts[3] = {
        ImVec2(PlayheadX - 6.0f, AreaOrigin.y + 1.0f),
        ImVec2(PlayheadX + 6.0f, AreaOrigin.y + 1.0f),
        ImVec2(PlayheadX, AreaOrigin.y + 11.0f)
    };
    DL->AddTriangleFilled(HeadPts[0], HeadPts[1], HeadPts[2], IM_COL32(245, 76, 76, 255));
    DL->PopClipRect();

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

    // Right-click skeletal section context menu
    if (bOpenSecContextMenu)
    {
        bOpenSecContextMenu = false;
        ImGui::OpenPopup("##SeqSecCtx");
    }
    if (ImGui::BeginPopup("##SeqSecCtx"))
    {
        if (FSkeletalAnimTrack* Tr = Seq.FindSkeletalTrack(ContextMenuSecNodeId))
        {
            if (ContextMenuSecIndex >= 0 && static_cast<size_t>(ContextMenuSecIndex) < Tr->Sections.size())
            {
                FSkeletalAnimSection& Sec = Tr->Sections[static_cast<size_t>(ContextMenuSecIndex)];
                FSceneNode* TargetNode = World.FindNode(Tr->TargetNodeId);
                const uint32 ClipCount = GetSkelClipCount(TargetNode);
                for (uint32 c = 0; c < ClipCount; ++c)
                {
                    const FString CName = ResolveSkelClipName(TargetNode, c);
                    if (ImGui::MenuItem(("片段: " + CName).c_str(), nullptr, Sec.ClipIndex == c))
                    {
                        Sec.ClipIndex = c;
                        Res.bSequenceModifiedOrScrubbed = true;
                    }
                }
                ImGui::Separator();
                if (ImGui::MenuItem("删除片段"))
                {
                    Tr->RemoveSection(ContextMenuSecIndex);
                    if (SelectedSkelTrackNodeId == ContextMenuSecNodeId && SelectedSectionIndex == ContextMenuSecIndex)
                    {
                        SelectedSectionIndex = -1;
                    }
                    Res.bSequenceModifiedOrScrubbed = true;
                }
            }
        }
        ImGui::EndPopup();
    }

    if (PendingRemoveSkelTrackId != 0)
    {
        Seq.RemoveSkeletalTrack(PendingRemoveSkelTrackId);
        if (SelectedSkelTrackNodeId == PendingRemoveSkelTrackId)
        {
            SelectedSkelTrackNodeId = 0;
            SelectedSectionIndex = -1;
        }
        ShowToast("已移除骨骼轨道");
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
    else if (FSkeletalAnimTrack* SelSkTr = Seq.FindSkeletalTrack(SelectedSkelTrackNodeId))
    {
        if (SelectedSectionIndex >= 0 && static_cast<size_t>(SelectedSectionIndex) < SelSkTr->Sections.size())
        {
            FSkeletalAnimSection& Sec = SelSkTr->Sections[static_cast<size_t>(SelectedSectionIndex)];
            FSceneNode* TargetNode = World.FindNode(SelSkTr->TargetNodeId);
            ImGui::Separator();

            ImGui::TextColored(ImVec4(0.42f, 0.88f, 1.0f, 1.0f), "[骨] %s #%d",
                SelSkTr->CachedNodeName.c_str(), SelectedSectionIndex);

            ImGui::SameLine();
            ImGui::SetNextItemWidth(140.0f);
            const uint32 ClipCount = GetSkelClipCount(TargetNode);
            const FString CurClipName = ResolveSkelClipName(TargetNode, Sec.ClipIndex);
            if (ImGui::BeginCombo("片段##SkSecClip", CurClipName.c_str()))
            {
                for (uint32 c = 0; c < ClipCount; ++c)
                {
                    const FString CName = ResolveSkelClipName(TargetNode, c);
                    const bool bSel = (Sec.ClipIndex == c);
                    if (ImGui::Selectable(CName.c_str(), bSel))
                    {
                        Sec.ClipIndex = c;
                        Res.bSequenceModifiedOrScrubbed = true;
                    }
                    if (bSel) ImGui::SetItemDefaultFocus();
                }
                ImGui::EndCombo();
            }

            ImGui::SameLine();
            ImGui::SetNextItemWidth(70.0f);
            if (ImGui::DragFloat("开始(s)##SkSecStart", &Sec.StartTime, 0.02f, 0.0f, std::max(0.0f, Sec.EndTime - 0.15f), "%.2f"))
                Res.bSequenceModifiedOrScrubbed = true;
            ImGui::SameLine();
            ImGui::SetNextItemWidth(70.0f);
            if (ImGui::DragFloat("结束(s)##SkSecEnd", &Sec.EndTime, 0.02f, Sec.StartTime + 0.15f, SafeDuration, "%.2f"))
                Res.bSequenceModifiedOrScrubbed = true;
            ImGui::SameLine();
            ImGui::SetNextItemWidth(62.0f);
            if (ImGui::DragFloat("倍速##SkSecRate", &Sec.PlayRate, 0.05f, 0.0f, 4.0f, "%.2fx"))
                Res.bSequenceModifiedOrScrubbed = true;
            ImGui::SameLine();
            if (ImGui::Checkbox("循环##SkSecLoop", &Sec.bLoop))
                Res.bSequenceModifiedOrScrubbed = true;
            ImGui::SameLine();
            ImGui::PushStyleColor(ImGuiCol_Button, ImVec4(0.65f, 0.18f, 0.18f, 0.90f));
            if (ImGui::SmallButton("删除片段##SkSecDel"))
            {
                SelSkTr->RemoveSection(SelectedSectionIndex);
                SelectedSectionIndex = -1;
                Res.bSequenceModifiedOrScrubbed = true;
            }
            ImGui::PopStyleColor();
        }
    }

    ImGui::End();
    return Res;
}
