#include "EditorPanelsInternal.h"

// ============================================================================
// SOutlinerPanel (Hierarchical Scene Graph Tree + Add/Delete/Drag-Reparent)
// ============================================================================
bool SOutlinerPanel::NodeMatchesFilter(const UWorld& World, uint64 NodeId, const FString& FilterLower) const
{
    const FSceneNode* N = World.FindNode(NodeId);
    if (!N) return false;
    if (N->Type == ESceneNodeType::PostProcessAndGI || N->Type == ESceneNodeType::SkyAtmosphere)
        return false;
    if (FilterLower.empty()) return true;
    if (ToLowerAscii(N->Name).find(FilterLower) != FString::npos) return true;
    for (uint64 ChildId : N->ChildIds)
    {
        if (NodeMatchesFilter(World, ChildId, FilterLower)) return true;
    }
    return false;
}

void SOutlinerPanel::DrawNodeTree(UWorld& World, uint64 NodeId, const FString& FilterLower)
{
    FSceneNode* Node = World.FindNode(NodeId);
    if (!Node ||
        Node->Type == ESceneNodeType::PostProcessAndGI ||
        Node->Type == ESceneNodeType::SkyAtmosphere ||
        !NodeMatchesFilter(World, NodeId, FilterLower))
    {
        return;
    }

    ImGui::PushID(static_cast<int>(Node->Id));
    const bool bHasChildren = !Node->ChildIds.empty();
    const bool bSelected = (SelectedNodeId == Node->Id);
    const auto& C = EditorUI::GetEditorUiPalette();
    const float Scale = EditorUI::GetEditorUiScale();

    ImGuiTreeNodeFlags Flags =
        ImGuiTreeNodeFlags_OpenOnArrow |
        ImGuiTreeNodeFlags_OpenOnDoubleClick |
        ImGuiTreeNodeFlags_SpanAvailWidth |
        ImGuiTreeNodeFlags_AllowOverlap |
        ImGuiTreeNodeFlags_DefaultOpen |
        ImGuiTreeNodeFlags_FramePadding;
    if (!bHasChildren) Flags |= ImGuiTreeNodeFlags_Leaf | ImGuiTreeNodeFlags_NoTreePushOnOpen;
    if (bSelected) Flags |= ImGuiTreeNodeFlags_Selected;

    const float RowStartX = ImGui::GetCursorScreenPos().x;
    const float RowAvailW = ImGui::GetContentRegionAvail().x;
    const float RowH = ImGui::GetFrameHeight();
    const float EyeBtnW = 24.0f * Scale;

    if (bSelected)
    {
        ImGui::PushStyleColor(ImGuiCol_Header, C.AccentActive);
        ImGui::PushStyleColor(ImGuiCol_HeaderHovered, C.Accent);
        ImGui::PushStyleColor(ImGuiCol_HeaderActive, C.AccentActive);
        ImGui::PushStyleColor(ImGuiCol_Text, ImVec4(1.0f, 1.0f, 1.0f, 1.0f));
    }
    ImGui::PushStyleVar(ImGuiStyleVar_FramePadding, ImVec2(4.0f * Scale, 3.0f * Scale));
    ImGui::SetNextItemAllowOverlap();
    // Keep ImGuiCol_Text visible so native expand/collapse arrow renders crisply; empty label because we draw custom icon + text.
    const bool bOpen = ImGui::TreeNodeEx("##node", Flags, "");
    ImGui::PopStyleVar();
    if (bSelected)
    {
        ImGui::PopStyleColor(4);
    }

    const ImVec2 ItemMin = ImGui::GetItemRectMin();
    const ImVec2 ItemMax = ImGui::GetItemRectMax();
    const float MidY = (ItemMin.y + ItemMax.y) * 0.5f;
    const float EyeMinX = ItemMax.x - EyeBtnW;
    const bool bMouseInEye = (ImGui::GetIO().MousePos.x >= EyeMinX && ImGui::GetIO().MousePos.x <= ItemMax.x &&
                              ImGui::GetIO().MousePos.y >= ItemMin.y && ImGui::GetIO().MousePos.y <= ItemMax.y);

    if (ImGui::IsItemClicked() && !ImGui::IsItemToggledOpen() && !bMouseInEye)
    {
        SelectedNodeId = Node->Id;
        bNodeJustClicked = true;
    }
    ImDrawList* DL = ImGui::GetWindowDrawList();

    // Use RowStartX captured BEFORE TreeNodeEx (never post-TreePush cursor!) so sibling folders align identically.
    const float ArrowW = ImGui::GetTreeNodeToLabelSpacing();
    const float DotX = RowStartX + ArrowW + 2.0f * Scale;
    const float DotR = 3.6f * Scale;
    const ImU32 TypeCol = Node->bEnabled ? NodeTypeColor(Node->Type) : EditorUI::UiHexCol32(0x525B6D);
    if (Node->Type == ESceneNodeType::Folder)
    {
        EditorUI::DrawIcon(EditorUI::EEditorIcon::Folder, ImVec2(DotX, MidY), TypeCol, 12.0f * Scale);
    }
    else
    {
        DL->AddRectFilled(ImVec2(DotX - DotR, MidY - DotR), ImVec2(DotX + DotR, MidY + DotR), TypeCol, 2.0f * Scale);
    }

    const float TextX = DotX + 11.0f * Scale;
    const float MaxTextW = std::max(20.0f, (RowStartX + RowAvailW - EyeBtnW - 4.0f * Scale) - TextX);
    const ImU32 TextCol = bSelected
        ? IM_COL32(255, 255, 255, 255)
        : ImGui::GetColorU32(Node->bEnabled ? C.Text : C.TextMuted);
    EditorUI::DrawLabelEllipsis(ImVec2(TextX, MidY), MaxTextW, Node->Name, TextCol);

    // Drag source for reparenting (bound to TreeNodeEx item, NOT the eye button!)
    if (Node->Type != ESceneNodeType::Camera && Node->Type != ESceneNodeType::PostProcessAndGI)
    {
        if (ImGui::BeginDragDropSource(ImGuiDragDropFlags_None))
        {
            const uint64 PayloadId = Node->Id;
            ImGui::SetDragDropPayload("UNICORN_SCENE_NODE", &PayloadId, sizeof(PayloadId));
            ImGui::Text("移动节点: %s", Node->Name.c_str());
            ImGui::EndDragDropSource();
        }
    }

    // Drop target to make dragged node a child of this node
    if (ImGui::BeginDragDropTarget())
    {
        if (const ImGuiPayload* Payload = ImGui::AcceptDragDropPayload("UNICORN_SCENE_NODE"))
        {
            const uint64 DraggedId = *static_cast<const uint64*>(Payload->Data);
            World.ReparentNode(DraggedId, Node->Id);
        }
        ImGui::EndDragDropTarget();
    }

    // Right-click context menu
    if (ImGui::BeginPopupContextItem("##NodeCtx"))
    {
        SelectedNodeId = Node->Id;
        bNodeJustClicked = true;
        if (ImGui::MenuItem("在此节点下添加点光源 (带阴影)"))
        {
            if (FSceneNode* PL = World.AddPointLightNode(WorldPosOfNode(*Node) + FVector(0.0f, 120.0f, 80.0f), Node->Id, true))
                SelectedNodeId = PL->Id;
        }
        if (ImGui::MenuItem("在此节点下添加点光源 (无阴影)"))
        {
            if (FSceneNode* PL = World.AddPointLightNode(WorldPosOfNode(*Node) + FVector(0.0f, 120.0f, 80.0f), Node->Id, false))
                SelectedNodeId = PL->Id;
        }
        if (ImGui::MenuItem("在此节点下添加粒子发射器"))
        {
            if (FSceneNode* Em = World.AddParticleEmitterNode(WorldPosOfNode(*Node) + FVector(0.0f, 120.0f, 60.0f), Node->Id))
                SelectedNodeId = Em->Id;
        }
        if (ImGui::MenuItem("在此节点下添加公告牌"))
        {
            if (FSceneNode* BB = World.AddBillboardNode(WorldPosOfNode(*Node) + FVector(0.0f, 120.0f, 60.0f), Node->Id))
                SelectedNodeId = BB->Id;
        }
        if (ImGui::MenuItem("在此节点下添加贴花"))
        {
            if (FSceneNode* D = World.AddDecalNode(WorldPosOfNode(*Node) + FVector(0.0f, 120.0f, 0.0f), Node->Id))
                SelectedNodeId = D->Id;
        }
        if (ImGui::MenuItem("在此节点下添加半透明物体"))
        {
            if (FSceneNode* T = World.AddTranslucentNode(WorldPosOfNode(*Node) + FVector(0.0f, 120.0f, 60.0f), Node->Id))
                SelectedNodeId = T->Id;
        }
        if (ImGui::MenuItem("在此节点下添加骨骼角色"))
        {
            if (FSceneNode* Sk = World.AddSkeletalMeshNode(WorldPosOfNode(*Node) + FVector(0.0f, 120.0f, 0.0f), Node->Id))
                SelectedNodeId = Sk->Id;
        }
        if (ImGui::MenuItem("在此节点下添加植被簇"))
        {
            if (FSceneNode* V = World.AddVegetationNode(WorldPosOfNode(*Node) + FVector(0.0f, 120.0f, 0.0f), Node->Id))
                SelectedNodeId = V->Id;
        }
        if (ImGui::MenuItem("在此节点下添加分组"))
        {
            if (FSceneNode* F = World.CreateNode("新分组", ESceneNodeType::Folder, Node->Id))
                SelectedNodeId = F->Id;
        }
        if (Node->Type != ESceneNodeType::Camera && Node->Type != ESceneNodeType::PostProcessAndGI)
        {
            ImGui::Separator();
            if (ImGui::MenuItem("复制节点"))
            {
                if (FSceneNode* Copy = World.DuplicateNode(Node->Id))
                    SelectedNodeId = Copy->Id;
            }
        }
        if (Node->bRemovable)
        {
            ImGui::Separator();
            if (ImGui::MenuItem("删除节点"))
            {
                PendingDeleteNodeId = Node->Id;
            }
        }
        ImGui::EndPopup();
    }

    // Right-aligned eye visibility toggle icon placed AFTER TreeNodeEx drag/drop & context menu bindings
    const float EyeBtnH = std::max(RowH, ItemMax.y - ItemMin.y);
    const ImVec2 EyePos(EyeMinX, ItemMin.y);
    const ImVec2 SavedCursor = ImGui::GetCursorScreenPos();
    ImGui::SetCursorScreenPos(EyePos);
    if (ImGui::InvisibleButton("##eye", ImVec2(EyeBtnW, EyeBtnH)))
    {
        Node->bEnabled = !Node->bEnabled;
    }
    const bool bEyeHovered = ImGui::IsItemHovered();
    if (bEyeHovered)
    {
        DL->AddRectFilled(
            ImVec2(EyePos.x + 2.0f * Scale, EyePos.y + 2.0f * Scale),
            ImVec2(EyePos.x + EyeBtnW - 2.0f * Scale, EyePos.y + EyeBtnH - 2.0f * Scale),
            EditorUI::UiHexCol32(0xFFFFFF, bSelected ? 40 : 24), 4.0f * Scale);
    }
    const ImU32 EyeCol = bSelected
        ? IM_COL32(255, 255, 255, Node->bEnabled ? 235 : 130)
        : ImGui::GetColorU32(bEyeHovered ? C.Text : (Node->bEnabled ? C.TextMuted : ImVec4(0.32f, 0.36f, 0.44f, 0.7f)));
    EditorUI::DrawIcon(
        Node->bEnabled ? EditorUI::EEditorIcon::Eye : EditorUI::EEditorIcon::EyeOff,
        ImVec2(EyePos.x + EyeBtnW * 0.5f, MidY), EyeCol, 13.0f * Scale);
    if (bEyeHovered) ImGui::SetTooltip(Node->bEnabled ? "隐藏节点" : "显示节点");
    ImGui::SetCursorScreenPos(SavedCursor);

    if (bHasChildren && bOpen)
    {
        // Copy child IDs in case context menu adds/deletes nodes during iteration
        const TArray<uint64> ChildrenCopy = Node->ChildIds;
        for (uint64 ChildId : ChildrenCopy)
        {
            DrawNodeTree(World, ChildId, FilterLower);
        }
        ImGui::TreePop();
    }

    ImGui::PopID();
}

void SOutlinerPanel::Draw(UWorld& World)
{
    const FString Title = LOCTEXT("Panel_Outliner", "场景大纲").ToString() + "###OutlinerPanel";
    if (!ImGui::Begin(Title.c_str()))
    {
        ImGui::End();
        return;
    }

    // Default selection to Primary Sun on startup (never select hidden pseudo-nodes)
    const FSceneNode* CurrSel = (SelectedNodeId != 0) ? World.FindNode(SelectedNodeId) : nullptr;
    if (!CurrSel ||
        CurrSel->Type == ESceneNodeType::PostProcessAndGI ||
        CurrSel->Type == ESceneNodeType::SkyAtmosphere)
    {
        SelectedNodeId = (World.PrimarySunNodeId != 0) ? World.PrimarySunNodeId : 0;
        if (SelectedNodeId == 0)
        {
            for (const auto& N : World.Nodes)
            {
                if (N && N->Type != ESceneNodeType::PostProcessAndGI && N->Type != ESceneNodeType::SkyAtmosphere)
                {
                    SelectedNodeId = N->Id;
                    break;
                }
            }
        }
    }

    // Top bar: sleek search box + right-aligned "+" icon button (matching Reference 1)
    const float Scale = EditorUI::GetEditorUiScale();
    const float AddBtnSz = ImGui::GetFrameHeight();
    ImGui::SetNextItemWidth(std::max(60.0f, ImGui::GetContentRegionAvail().x - AddBtnSz - 6.0f * Scale));
    const float SavedRight = ImGui::GetContentRegionAvail().x - AddBtnSz - 6.0f * Scale;
    ImGui::BeginGroup();
    {
        const ImVec2 SP = ImGui::GetCursorScreenPos();
        const float SH = ImGui::GetFrameHeight();
        const float SW = std::max(60.0f, SavedRight);
        ImGui::SetNextItemWidth(SW);
        ImGui::PushStyleVar(ImGuiStyleVar_FramePadding, ImVec2(SH * 0.92f, ImGui::GetStyle().FramePadding.y));
        ImGui::InputText("##SearchNodes", SearchBuf, sizeof(SearchBuf), ImGuiInputTextFlags_EscapeClearsAll);
        ImGui::PopStyleVar();
        EditorUI::DrawIcon(EditorUI::EEditorIcon::Search, ImVec2(SP.x + SH * 0.46f, SP.y + SH * 0.5f),
            ImGui::GetColorU32(EditorUI::GetEditorUiPalette().TextMuted), 13.0f * Scale);
        if (SearchBuf[0] == '\0' && !ImGui::IsItemActive())
        {
            EditorUI::DrawLabelEllipsis(ImVec2(SP.x + SH * 0.92f, SP.y + SH * 0.5f), SW - SH,
                LOCTEXT("Outliner_Search", "搜索场景对象...").ToString(),
                ImGui::GetColorU32(EditorUI::GetEditorUiPalette().TextMuted));
        }
    }
    ImGui::EndGroup();
    ImGui::SameLine(0.0f, 6.0f * Scale);
    if (EditorUI::IconButton("##AddNodeBtn", EditorUI::EEditorIcon::Plus, "添加场景节点", false, AddBtnSz))
    {
        ImGui::OpenPopup("##AddSceneNodePopup");
    }
    if (ImGui::BeginPopup("##AddSceneNodePopup"))
    {
        const FVector SpawnPos = World.Camera.Position + FVector(
            std::cos(DegreesToRadians(World.Camera.YawDeg)) * 220.0f,
            std::sin(DegreesToRadians(World.Camera.YawDeg)) * 220.0f,
            40.0f);
        if (ImGui::MenuItem("点光源 (投射阴影)"))
        {
            if (FSceneNode* PL = World.AddPointLightNode(SpawnPos, World.RootLightsFolderId, true))
            {
                SelectedNodeId = PL->Id;
                bNodeJustClicked = true;
            }
        }
        if (ImGui::MenuItem("点光源 (无阴影)"))
        {
            if (FSceneNode* PL = World.AddPointLightNode(SpawnPos, World.RootLightsFolderId, false))
            {
                SelectedNodeId = PL->Id;
                bNodeJustClicked = true;
            }
        }
        if (ImGui::MenuItem("方向光 (DirectionalLight)"))
        {
            if (FSceneNode* DL = World.AddDirectionalLightNode(World.RootLightsFolderId))
            {
                SelectedNodeId = DL->Id;
                bNodeJustClicked = true;
            }
        }
        ImGui::Separator();
        if (ImGui::MenuItem("粒子发射器 (ParticleEmitter)"))
        {
            if (FSceneNode* Em = World.AddParticleEmitterNode(SpawnPos, World.RootEffectsFolderId))
            {
                SelectedNodeId = Em->Id;
                bNodeJustClicked = true;
            }
        }
        if (ImGui::MenuItem("公告牌 (Billboard)"))
        {
            if (FSceneNode* BB = World.AddBillboardNode(SpawnPos, World.RootEffectsFolderId))
            {
                SelectedNodeId = BB->Id;
                bNodeJustClicked = true;
            }
        }
        if (ImGui::MenuItem("延迟贴花 (Decal)"))
        {
            if (FSceneNode* D = World.AddDecalNode(FVector(SpawnPos.X, SpawnPos.Y, World.SceneBounds.Min.Z + 5.0f), World.RootEffectsFolderId))
            {
                SelectedNodeId = D->Id;
                bNodeJustClicked = true;
            }
        }
        if (ImGui::MenuItem("半透明物体 (TranslucentMesh)"))
        {
            if (FSceneNode* T = World.AddTranslucentNode(SpawnPos, World.RootEffectsFolderId))
            {
                SelectedNodeId = T->Id;
                bNodeJustClicked = true;
            }
        }
        if (ImGui::MenuItem("骨骼角色 (SkeletalMesh)"))
        {
            if (FSceneNode* Sk = World.AddSkeletalMeshNode(FVector(SpawnPos.X, SpawnPos.Y, World.SceneBounds.Min.Z), World.RootEffectsFolderId))
            {
                SelectedNodeId = Sk->Id;
                bNodeJustClicked = true;
            }
        }
        if (ImGui::MenuItem("植被簇 (Vegetation)"))
        {
            if (FSceneNode* V = World.AddVegetationNode(FVector(SpawnPos.X, SpawnPos.Y, World.SceneBounds.Min.Z), World.RootEffectsFolderId))
            {
                SelectedNodeId = V->Id;
                bNodeJustClicked = true;
            }
        }
        ImGui::Separator();
        if (ImGui::MenuItem("分组节点 (Folder)"))
        {
            if (FSceneNode* F = World.CreateNode("新分组", ESceneNodeType::Folder, 0))
            {
                SelectedNodeId = F->Id;
                bNodeJustClicked = true;
            }
        }
        ImGui::EndPopup();
    }

    // Remove redundant duplicate search bar below popup
    ImGui::Separator();

    const float StatusBarH = ImGui::GetTextLineHeight() + 10.0f * Scale;
    ImGui::PushStyleColor(ImGuiCol_ChildBg, ImVec4(0, 0, 0, 0));
    ImGui::BeginChild("##OutlinerTree", ImVec2(0.0f, -StatusBarH), false);
    ImGui::PopStyleColor();

    const FString FilterLower = ToLowerAscii(SearchBuf);
    const TArray<FSceneNode*> Roots = World.GetRootNodes();
    for (FSceneNode* Root : Roots)
    {
        if (Root) DrawNodeTree(World, Root->Id, FilterLower);
    }

    // Empty area drop target moves dragged node to root
    ImVec2 Remain = ImGui::GetContentRegionAvail();
    if (Remain.y > 16.0f)
    {
        ImGui::InvisibleButton("##RootDropZone", ImVec2(std::max(10.0f, Remain.x), Remain.y));
        if (ImGui::BeginDragDropTarget())
        {
            if (const ImGuiPayload* Payload = ImGui::AcceptDragDropPayload("UNICORN_SCENE_NODE"))
            {
                const uint64 DraggedId = *static_cast<const uint64*>(Payload->Data);
                World.ReparentNode(DraggedId, 0);
            }
            ImGui::EndDragDropTarget();
        }
    }
    ImGui::EndChild();

    // Bottom status bar matching Reference 1
    ImGui::Separator();
    const auto& C = EditorUI::GetEditorUiPalette();
    ImGui::TextColored(C.TextMuted, "已选中: %d 个对象", SelectedNodeId != 0 ? 1 : 0);
    const char* CoordHint = "左手系 Z-Up (cm)";
    const float CHW = ImGui::CalcTextSize(CoordHint).x;
    if (ImGui::GetContentRegionAvail().x > CHW + 10.0f)
    {
        ImGui::SameLine(ImGui::GetWindowWidth() - CHW - ImGui::GetStyle().WindowPadding.x);
        ImGui::TextColored(C.TextMuted, "%s", CoordHint);
    }

    if (PendingDeleteNodeId != 0)
    {
        const uint64 ToDel = PendingDeleteNodeId;
        PendingDeleteNodeId = 0;
        if (World.DeleteNode(ToDel) && SelectedNodeId == ToDel)
        {
            SelectedNodeId = World.PrimarySunNodeId;
        }
    }

    ImGui::End();
}

