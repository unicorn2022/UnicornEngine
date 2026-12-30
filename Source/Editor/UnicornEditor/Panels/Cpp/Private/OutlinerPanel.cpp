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
    ImGuiTreeNodeFlags Flags =
        ImGuiTreeNodeFlags_OpenOnArrow |
        ImGuiTreeNodeFlags_SpanAvailWidth |
        ImGuiTreeNodeFlags_DefaultOpen;
    if (!bHasChildren) Flags |= ImGuiTreeNodeFlags_Leaf | ImGuiTreeNodeFlags_NoTreePushOnOpen;
    if (SelectedNodeId == Node->Id) Flags |= ImGuiTreeNodeFlags_Selected;

    // Visibility / enable toggle dot
    ImGui::Checkbox("##en", &Node->bEnabled);
    ImGui::SameLine(0.0f, 4.0f);

    const char* Badge = NodeTypeBadge(Node->Type);
    ImGui::PushStyleColor(ImGuiCol_Text, Node->bEnabled ? NodeTypeColor(Node->Type) : IM_COL32(120, 126, 136, 180));
    char Label[256]{};
    std::snprintf(Label, sizeof(Label), "%s %s", Badge, Node->Name.c_str());
    const bool bOpen = ImGui::TreeNodeEx("##node", Flags, "%s", Label);
    ImGui::PopStyleColor();

    if (ImGui::IsItemClicked() && !ImGui::IsItemToggledOpen())
    {
        SelectedNodeId = Node->Id;
        bNodeJustClicked = true;
    }

    // Drag source for reparenting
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

    // Top bar: "+ 添加节点" menu + search input
    if (ImGui::Button(LOCTEXT("Outliner_AddNode", "+ 添加节点").ToString().c_str()))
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

    ImGui::SameLine();
    ImGui::SetNextItemWidth(ImGui::GetContentRegionAvail().x);
    ImGui::InputTextWithHint("##SearchNodes", LOCTEXT("Outliner_Search", "搜索节点...").ToString().c_str(), SearchBuf, sizeof(SearchBuf));
    ImGui::Separator();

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

