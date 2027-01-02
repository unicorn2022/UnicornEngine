#include "AnimStateMachinePanel.h"
#include "Localization/LocalizationManager.h"

#include <imgui.h>
#include <algorithm>
#include <cmath>
#include <cstdio>
#include <cstring>

namespace
{
    FString ResolveClipLabel(const FSceneNode* Node, uint32 ClipIndex)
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

    void DrawArrowLine(ImDrawList* DL, ImVec2 P0, ImVec2 P1, ImU32 Color, float Thickness, const char* Label = nullptr)
    {
        const float Dx = P1.x - P0.x;
        const float Dy = P1.y - P0.y;
        const float Len = std::hypot(Dx, Dy);
        if (Len < 1.0f) return;

        DL->AddLine(P0, P1, Color, Thickness);

        const float Ux = Dx / Len;
        const float Uy = Dy / Len;
        const float ArrowLen = 9.0f;
        const float ArrowW = 4.5f;
        const ImVec2 Tip = P1;
        const ImVec2 Base(Tip.x - Ux * ArrowLen, Tip.y - Uy * ArrowLen);
        const ImVec2 Left(Base.x - Uy * ArrowW, Base.y + Ux * ArrowW);
        const ImVec2 Right(Base.x + Uy * ArrowW, Base.y - Ux * ArrowW);
        DL->AddTriangleFilled(Tip, Left, Right, Color);

        if (Label && Label[0] != '\0')
        {
            const ImVec2 TextSize = ImGui::CalcTextSize(Label);
            const ImVec2 Mid((P0.x + P1.x) * 0.5f, (P0.y + P1.y) * 0.5f);
            const ImVec2 BgMin(Mid.x - TextSize.x * 0.5f - 4.0f, Mid.y - TextSize.y * 0.5f - 2.0f);
            const ImVec2 BgMax(Mid.x + TextSize.x * 0.5f + 4.0f, Mid.y + TextSize.y * 0.5f + 2.0f);
            DL->AddRectFilled(BgMin, BgMax, IM_COL32(20, 24, 32, 230), 3.0f);
            DL->AddRect(BgMin, BgMax, Color, 3.0f, 0, 1.0f);
            DL->AddText(ImVec2(Mid.x - TextSize.x * 0.5f, Mid.y - TextSize.y * 0.5f), IM_COL32(232, 238, 248, 255), Label);
        }
    }

    ImVec2 ClipPointToRectBorder(ImVec2 Center, ImVec2 Target, float HalfW, float HalfH)
    {
        const float Dx = Target.x - Center.x;
        const float Dy = Target.y - Center.y;
        if (std::abs(Dx) < 1e-4f && std::abs(Dy) < 1e-4f) return Center;
        const float Tx = (std::abs(Dx) > 1e-4f) ? (HalfW / std::abs(Dx)) : 1e9f;
        const float Ty = (std::abs(Dy) > 1e-4f) ? (HalfH / std::abs(Dy)) : 1e9f;
        const float T = std::min(Tx, Ty);
        return ImVec2(Center.x + Dx * T, Center.y + Dy * T);
    }
}

void SAnimStateMachinePanel::Draw(UWorld& World, uint64& InOutSelectedNodeId, float DeltaSec)
{
    if (StatusToastTimer > 0.0f)
    {
        StatusToastTimer = std::max(0.0f, StatusToastTimer - DeltaSec);
    }

    const FString Title = LOCTEXT("Panel_AnimStateMachine", "动画状态机").ToString() + "###AnimStateMachinePanel";
    if (!ImGui::Begin(Title.c_str()))
    {
        ImGui::End();
        return;
    }

    auto ShowToast = [&](const FString& Msg)
    {
        StatusToast = Msg;
        StatusToastTimer = 2.8f;
    };

    // Gather all skeletal nodes
    TArray<FSceneNode*> SkelNodes;
    for (const auto& N : World.Nodes)
    {
        if (N && N->Type == ESceneNodeType::SkeletalMesh)
        {
            SkelNodes.push_back(N.get());
        }
    }

    if (SkelNodes.empty())
    {
        ImGui::TextDisabled("当前场景中没有骨骼网格节点 (SkeletalMesh)。请打开带骨骼动画的场景（如 LuoTianyiDate.uscene）。");
        ImGui::End();
        return;
    }

    // Track selected skeletal node or fall back to first available
    FSceneNode* SelNode = World.FindNode(InOutSelectedNodeId);
    if (SelNode && SelNode->Type == ESceneNodeType::SkeletalMesh)
    {
        ActiveSkelNodeId = SelNode->Id;
    }
    FSceneNode* Node = World.FindNode(ActiveSkelNodeId);
    if (!Node || Node->Type != ESceneNodeType::SkeletalMesh)
    {
        Node = SkelNodes.front();
        ActiveSkelNodeId = Node->Id;
    }

    FAnimStateMachine& SM = Node->SkelStateMachine;
    if (SM.States.empty() && Node->SkelMesh && Node->SkelMesh->HasSkeleton())
    {
        SM = FAnimStateMachine::CreateDefaultForSkeleton(Node->SkelMesh->RenderData.Skeleton);
    }

    // ------------------------------------------------------------------------
    // 1. Top Toolbar
    // ------------------------------------------------------------------------
    ImGui::SetNextItemWidth(180.0f);
    if (ImGui::BeginCombo("##SMNodeSel", Node->Name.c_str()))
    {
        for (FSceneNode* SN : SkelNodes)
        {
            const bool bSel = (SN->Id == Node->Id);
            if (ImGui::Selectable(SN->Name.c_str(), bSel))
            {
                ActiveSkelNodeId = SN->Id;
                InOutSelectedNodeId = SN->Id;
                Node = SN;
                SelectedStateIdx = 0;
            }
            if (bSel) ImGui::SetItemDefaultFocus();
        }
        ImGui::EndCombo();
    }

    ImGui::SameLine();
    ImGui::SetNextItemWidth(145.0f);
    int ModeIdx = static_cast<int>(Node->SkelAnimMode);
    const char* ModeItems[] = { "单片段 (SingleClip)", "动画序列 (Sequencer)", "状态机 (StateMachine)" };
    if (ImGui::Combo("##SMDriverMode", &ModeIdx, ModeItems, 3))
    {
        Node->SkelAnimMode = static_cast<ESkeletalAnimMode>(ModeIdx);
        ShowToast(FString("已切换驱动模式: ") + ModeItems[ModeIdx]);
    }

    ImGui::SameLine();
    if (ImGui::SmallButton("重置默认 Locomotion"))
    {
        if (Node->SkelMesh && Node->SkelMesh->HasSkeleton())
        {
            SM = FAnimStateMachine::CreateDefaultForSkeleton(Node->SkelMesh->RenderData.Skeleton);
            Node->SkelAnimMode = ESkeletalAnimMode::StateMachine;
            SelectedStateIdx = 0;
            ShowToast("已重置默认 Locomotion 状态机");
        }
    }

    ImGui::SameLine();
    if (ImGui::SmallButton("+ 添加状态"))
    {
        FAnimStateNode NewS;
        NewS.Name = "State_" + std::to_string(SM.States.size());
        NewS.ClipIndex = Node->SkelMesh && Node->SkelMesh->HasSkeleton()
            ? (static_cast<uint32>(SM.States.size()) % std::max<uint32>(1u, Node->SkelMesh->RenderData.Skeleton.GetClipCount()))
            : 0u;
        NewS.EditorPos = FVector2D(60.0f + static_cast<float>(SM.States.size()) * 190.0f, 195.0f);
        SM.States.push_back(std::move(NewS));
        SelectedStateIdx = static_cast<int32>(SM.States.size()) - 1;
    }

    ImGui::SameLine();
    if (ImGui::SmallButton("+ 添加过渡") && SM.States.size() >= 2)
    {
        FAnimStateTransition Tr;
        Tr.FromState = std::clamp(SelectedStateIdx, 0, static_cast<int32>(SM.States.size()) - 1);
        Tr.ToState = (Tr.FromState + 1) % static_cast<int32>(SM.States.size());
        Tr.ParamName = "Speed";
        Tr.Op = EAnimCompareOp::Greater;
        Tr.Threshold = 100.0f;
        Tr.BlendDuration = 0.35f;
        SM.Transitions.push_back(std::move(Tr));
    }

    // Quick Speed parameter preview controls
    float Speed = SM.GetFloatParam("Speed", 0.0f);
    ImGui::SameLine();
    ImGui::TextDisabled("|");
    ImGui::SameLine();
    ImGui::SetNextItemWidth(130.0f);
    if (ImGui::SliderFloat("Speed##SMQuickSpeed", &Speed, 0.0f, 400.0f, "%.0f"))
    {
        SM.SetFloatParam("Speed", Speed);
        Node->SkelAnimMode = ESkeletalAnimMode::StateMachine;
    }
    ImGui::SameLine();
    if (ImGui::SmallButton("待机(0)"))
    {
        SM.SetFloatParam("Speed", 0.0f);
        Node->SkelAnimMode = ESkeletalAnimMode::StateMachine;
    }
    ImGui::SameLine();
    if (ImGui::SmallButton("行走(120)"))
    {
        SM.SetFloatParam("Speed", 120.0f);
        Node->SkelAnimMode = ESkeletalAnimMode::StateMachine;
    }
    ImGui::SameLine();
    if (ImGui::SmallButton("奔跑(300)"))
    {
        SM.SetFloatParam("Speed", 300.0f);
        Node->SkelAnimMode = ESkeletalAnimMode::StateMachine;
    }

    if (StatusToastTimer > 0.0f && !StatusToast.empty())
    {
        ImGui::SameLine();
        ImGui::TextColored(ImVec4(0.38f, 0.90f, 0.72f, 1.0f), "| %s", StatusToast.c_str());
    }

    ImGui::Separator();

    // ------------------------------------------------------------------------
    // 2. Main Split: Graph Canvas (Left 64%) + Inspector (Right 36%)
    // ------------------------------------------------------------------------
    const float AvailW = std::max(360.0f, ImGui::GetContentRegionAvail().x);
    const float AvailH = std::max(100.0f, ImGui::GetContentRegionAvail().y);
    const float CanvasW = AvailW * 0.64f;

    ImGui::BeginChild("##SMGraphCanvas", ImVec2(CanvasW, AvailH), true, ImGuiWindowFlags_NoScrollbar | ImGuiWindowFlags_NoMove);
    ImDrawList* DL = ImGui::GetWindowDrawList();
    const ImVec2 Origin = ImGui::GetCursorScreenPos();
    const ImVec2 CanvasSize = ImGui::GetContentRegionAvail();

    // Background grid
    DL->AddRectFilled(Origin, ImVec2(Origin.x + CanvasSize.x, Origin.y + CanvasSize.y), IM_COL32(14, 17, 23, 255));
    const float GridStep = 32.0f;
    for (float x = 0.0f; x < CanvasSize.x; x += GridStep)
        DL->AddLine(ImVec2(Origin.x + x, Origin.y), ImVec2(Origin.x + x, Origin.y + CanvasSize.y), IM_COL32(28, 34, 46, 200));
    for (float y = 0.0f; y < CanvasSize.y; y += GridStep)
        DL->AddLine(ImVec2(Origin.x, Origin.y + y), ImVec2(Origin.x + CanvasSize.x, Origin.y + y), IM_COL32(28, 34, 46, 200));

    constexpr float NodeW = 152.0f;
    constexpr float NodeH = 62.0f;
    constexpr float HalfW = NodeW * 0.5f;
    constexpr float HalfH = NodeH * 0.5f;

    // Draw transitions first
    for (size_t ti = 0; ti < SM.Transitions.size(); ++ti)
    {
        const auto& Tr = SM.Transitions[ti];
        if (Tr.FromState < 0 || Tr.ToState < 0 ||
            static_cast<size_t>(Tr.FromState) >= SM.States.size() ||
            static_cast<size_t>(Tr.ToState) >= SM.States.size())
        {
            continue;
        }
        const auto& SFrom = SM.States[static_cast<size_t>(Tr.FromState)];
        const auto& STo   = SM.States[static_cast<size_t>(Tr.ToState)];

        ImVec2 C0(Origin.x + SFrom.EditorPos.X + HalfW, Origin.y + SFrom.EditorPos.Y + HalfH);
        ImVec2 C1(Origin.x + STo.EditorPos.X + HalfW,   Origin.y + STo.EditorPos.Y + HalfH);

        // Slight perpendicular offset so bidirectional arrows do not overlap
        const float Dx = C1.x - C0.x;
        const float Dy = C1.y - C0.y;
        const float Len = std::max(1.0f, std::hypot(Dx, Dy));
        const float Nx = -Dy / Len;
        const float Ny = Dx / Len;
        const float Off = 12.0f;
        C0 = ImVec2(C0.x + Nx * Off, C0.y + Ny * Off);
        C1 = ImVec2(C1.x + Nx * Off, C1.y + Ny * Off);

        const ImVec2 P0 = ClipPointToRectBorder(C0, C1, HalfW, HalfH);
        const ImVec2 P1 = ClipPointToRectBorder(C1, C0, HalfW, HalfH);

        const bool bActiveBlend = SM.IsBlending() && SM.PrevState == Tr.FromState && SM.CurrentState == Tr.ToState;
        const ImU32 LineCol = bActiveBlend ? IM_COL32(72, 232, 255, 255) : IM_COL32(150, 165, 190, 210);
        char Badge[64]{};
        std::snprintf(Badge, sizeof(Badge), "%s %s %.0f (%.2fs)",
            Tr.ParamName.c_str(), AnimCompareOpSymbol(Tr.Op), Tr.Threshold, Tr.BlendDuration);
        DrawArrowLine(DL, P0, P1, LineCol, bActiveBlend ? 2.6f : 1.5f, Badge);
    }

    // Draw state nodes + drag handling
    const ImVec2 MousePos = ImGui::GetIO().MousePos;
    const bool bMouseClicked = ImGui::IsMouseClicked(ImGuiMouseButton_Left);
    const bool bMouseDown = ImGui::IsMouseDown(ImGuiMouseButton_Left);
    const bool bCanvasHovered = ImGui::IsWindowHovered();

    for (int32 i = 0; i < static_cast<int32>(SM.States.size()); ++i)
    {
        auto& S = SM.States[static_cast<size_t>(i)];
        const ImVec2 NMin(Origin.x + S.EditorPos.X, Origin.y + S.EditorPos.Y);
        const ImVec2 NMax(NMin.x + NodeW, NMin.y + NodeH);
        const bool bHovered = bCanvasHovered &&
            MousePos.x >= NMin.x && MousePos.x <= NMax.x &&
            MousePos.y >= NMin.y && MousePos.y <= NMax.y;
        const bool bSelected = (SelectedStateIdx == i);
        const bool bIsCurrent = (Node->SkelAnimMode == ESkeletalAnimMode::StateMachine && SM.CurrentState == i);
        const bool bIsPrev = (Node->SkelAnimMode == ESkeletalAnimMode::StateMachine && SM.IsBlending() && SM.PrevState == i);

        if (bHovered && bMouseClicked && DragStateIdx == -1)
        {
            SelectedStateIdx = i;
            DragStateIdx = i;
            DragStartOffset = FVector2D(MousePos.x - NMin.x, MousePos.y - NMin.y);
        }

        const ImU32 BodyCol = bIsCurrent
            ? IM_COL32(34, 68, 52, 245)
            : (bIsPrev ? IM_COL32(42, 56, 78, 240) : IM_COL32(38, 42, 52, 240));
        const ImU32 BorderCol = bIsCurrent
            ? IM_COL32(82, 232, 148, 255)
            : (bSelected ? IM_COL32(255, 210, 72, 255) : IM_COL32(95, 108, 128, 220));
        const float BorderW = (bIsCurrent || bSelected) ? 2.4f : 1.2f;

        DL->AddRectFilled(NMin, NMax, BodyCol, 6.0f);
        DL->AddRect(NMin, NMax, BorderCol, 6.0f, 0, BorderW);

        // Header strip
        DL->AddRectFilled(NMin, ImVec2(NMax.x, NMin.y + 22.0f),
            bIsCurrent ? IM_COL32(44, 110, 76, 255) : IM_COL32(52, 58, 72, 255), 6.0f, ImDrawFlags_RoundCornersTop);
        DL->AddText(ImVec2(NMin.x + 8.0f, NMin.y + 4.0f), IM_COL32(240, 244, 250, 255), S.Name.c_str());

        if (i == SM.EntryState)
        {
            DL->AddText(ImVec2(NMax.x - 36.0f, NMin.y + 4.0f), IM_COL32(255, 220, 100, 255), "入口");
        }

        const FString ClipLabel = ResolveClipLabel(Node, S.ClipIndex);
        char SubBuf[96]{};
        std::snprintf(SubBuf, sizeof(SubBuf), "%s (%.1fx)", ClipLabel.c_str(), S.PlayRate);
        DL->AddText(ImVec2(NMin.x + 8.0f, NMin.y + 28.0f), IM_COL32(195, 204, 220, 255), SubBuf);

        // Progress bar for active/blending state
        if (bIsCurrent || bIsPrev)
        {
            const float BarY = NMax.y - 10.0f;
            DL->AddRectFilled(ImVec2(NMin.x + 8.0f, BarY), ImVec2(NMax.x - 8.0f, BarY + 4.0f), IM_COL32(20, 24, 30, 220), 2.0f);
            float FillFrac = 1.0f;
            ImU32 FillCol = IM_COL32(82, 232, 148, 255);
            if (SM.IsBlending())
            {
                FillFrac = bIsCurrent ? SM.GetBlendAlpha() : (1.0f - SM.GetBlendAlpha());
                FillCol = bIsCurrent ? IM_COL32(72, 232, 255, 255) : IM_COL32(255, 178, 80, 255);
            }
            DL->AddRectFilled(
                ImVec2(NMin.x + 8.0f, BarY),
                ImVec2(NMin.x + 8.0f + (NodeW - 16.0f) * std::clamp(FillFrac, 0.0f, 1.0f), BarY + 4.0f),
                FillCol, 2.0f);
        }
    }

    if (DragStateIdx >= 0)
    {
        if (!bMouseDown)
        {
            DragStateIdx = -1;
        }
        else if (static_cast<size_t>(DragStateIdx) < SM.States.size())
        {
            auto& S = SM.States[static_cast<size_t>(DragStateIdx)];
            S.EditorPos.X = std::max(8.0f, MousePos.x - Origin.x - DragStartOffset.X);
            S.EditorPos.Y = std::max(8.0f, MousePos.y - Origin.y - DragStartOffset.Y);
        }
    }
    ImGui::EndChild();

    // ------------------------------------------------------------------------
    // 3. Right Inspector: Runtime Status / Selected State / Transitions
    // ------------------------------------------------------------------------
    ImGui::SameLine();
    ImGui::BeginChild("##SMInspector", ImVec2(0.0f, AvailH), true);

    if (Node->SkelAnimMode != ESkeletalAnimMode::StateMachine)
    {
        ImGui::TextColored(ImVec4(1.0f, 0.78f, 0.32f, 1.0f), "当前节点未处于状态机模式");
        if (ImGui::SmallButton("切换到状态机模式"))
        {
            Node->SkelAnimMode = ESkeletalAnimMode::StateMachine;
        }
    }
    else
    {
        ImGui::TextColored(ImVec4(0.35f, 0.92f, 0.62f, 1.0f), "当前状态: %s", SM.GetCurrentStateName());
        if (SM.IsBlending())
        {
            char BlendText[96]{};
            std::snprintf(BlendText, sizeof(BlendText), "过渡混合: %s -> %s (%.0f%%)",
                SM.GetPrevStateName(), SM.GetCurrentStateName(), SM.GetBlendAlpha() * 100.0f);
            ImGui::ProgressBar(SM.GetBlendAlpha(), ImVec2(-1.0f, 0.0f), BlendText);
        }
        else
        {
            ImGui::TextDisabled("状态稳定播放中 (t=%.2fs)", SM.StateTime);
        }
    }

    ImGui::Separator();
    if (SelectedStateIdx >= 0 && static_cast<size_t>(SelectedStateIdx) < SM.States.size())
    {
        auto& S = SM.States[static_cast<size_t>(SelectedStateIdx)];
        ImGui::Text("选中状态 (#%d)", SelectedStateIdx);
        char NameBuf[128]{};
        std::strncpy(NameBuf, S.Name.c_str(), sizeof(NameBuf) - 1);
        if (ImGui::InputText("名称##SMStName", NameBuf, sizeof(NameBuf)))
        {
            S.Name = NameBuf;
        }

        if (Node->SkelMesh && Node->SkelMesh->HasSkeleton() && !Node->SkelMesh->RenderData.Skeleton.Clips.empty())
        {
            const auto& Clips = Node->SkelMesh->RenderData.Skeleton.Clips;
            int ClipIdx = static_cast<int>(std::min<uint32>(S.ClipIndex, static_cast<uint32>(Clips.size() - 1)));
            TArray<const char*> ClipNames;
            for (const auto& C : Clips) ClipNames.push_back(C.Name.c_str());
            if (ImGui::Combo("动画片段##SMStClip", &ClipIdx, ClipNames.data(), static_cast<int>(ClipNames.size())))
            {
                S.ClipIndex = static_cast<uint32>(ClipIdx);
            }
        }
        ImGui::DragFloat("播放倍速##SMStRate", &S.PlayRate, 0.05f, 0.0f, 4.0f, "%.2fx");
        ImGui::Checkbox("循环播放##SMStLoop", &S.bLoop);
        ImGui::SameLine();
        if (ImGui::SmallButton("强制过渡到此状态"))
        {
            Node->SkelAnimMode = ESkeletalAnimMode::StateMachine;
            SM.ForceTransitionTo(SelectedStateIdx, 0.35f);
        }
    }

    ImGui::Separator();
    ImGui::Text("过渡规则 (%zu)", SM.Transitions.size());
    int32 PendingDelTr = -1;
    for (int32 ti = 0; ti < static_cast<int32>(SM.Transitions.size()); ++ti)
    {
        auto& Tr = SM.Transitions[static_cast<size_t>(ti)];
        ImGui::PushID(ti + 5000);
        const char* FromName = (Tr.FromState >= 0 && static_cast<size_t>(Tr.FromState) < SM.States.size())
            ? SM.States[static_cast<size_t>(Tr.FromState)].Name.c_str() : "?";
        const char* ToName = (Tr.ToState >= 0 && static_cast<size_t>(Tr.ToState) < SM.States.size())
            ? SM.States[static_cast<size_t>(Tr.ToState)].Name.c_str() : "?";
        ImGui::Text("%s -> %s", FromName, ToName);
        ImGui::SameLine();
        ImGui::SetNextItemWidth(52.0f);
        int OpIdx = static_cast<int>(Tr.Op);
        const char* Ops[] = { ">", ">=", "<", "<=" };
        if (ImGui::Combo("##Op", &OpIdx, Ops, 4))
            Tr.Op = static_cast<EAnimCompareOp>(OpIdx);
        ImGui::SameLine();
        ImGui::SetNextItemWidth(56.0f);
        ImGui::DragFloat("##Thr", &Tr.Threshold, 2.0f, 0.0f, 400.0f, "%.0f");
        ImGui::SameLine();
        ImGui::SetNextItemWidth(52.0f);
        ImGui::DragFloat("##Bld", &Tr.BlendDuration, 0.02f, 0.0f, 2.0f, "%.2fs");
        ImGui::SameLine();
        if (ImGui::SmallButton("×"))
            PendingDelTr = ti;
        ImGui::PopID();
    }
    if (PendingDelTr >= 0)
    {
        SM.Transitions.erase(SM.Transitions.begin() + PendingDelTr);
    }

    ImGui::EndChild();
    ImGui::End();
}
