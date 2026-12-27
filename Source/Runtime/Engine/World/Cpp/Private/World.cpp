#include "World.h"
#include "AssetArchive.h"
#include "DynamicRHI.h"

namespace
{
    FRotator DirectionToRotator(const FVector& Dir)
    {
        const FVector N = Dir.GetSafeNormal();
        const float YawDeg = RadiansToDegrees(std::atan2(N.Y, N.X));
        const float PitchDeg = RadiansToDegrees(std::asin(std::clamp(N.Z, -0.9999f, 0.9999f)));
        return FRotator(PitchDeg, YawDeg, 0.0f);
    }

    FVector TransformPositionFromMatrix(const FMatrix& M)
    {
        return FVector(M.M[3][0], M.M[3][1], M.M[3][2]);
    }
}

UWorld::UWorld()
    : PhysicsScene(std::make_unique<FNullPhysicsScene>())
{
}

bool UWorld::LoadStaticMeshScene(
    const FString& ModelPath,
    uint32 InstanceCount,
    uint32 LightCount,
    FDynamicRHI& RHI)
{
    LoadedModelPath = ModelPath;
    RequestedInstances = std::max(1u, InstanceCount);
    RequestedLights = std::clamp(LightCount, 0u, 1024u);

    FAssetImportOptions ImportOpts;
    ImportOpts.bConvertToUECoords = true;
    ImportOpts.UniformScale = 100.0f;
    ImportOpts.bGenerateLODs = true;
    ImportOpts.bBuildMeshlets = true;

    PrimaryMesh = FAssetArchive::LoadOrCookStaticMesh(ModelPath, ImportOpts);
    if (!PrimaryMesh || !PrimaryMesh->IsValid())
    {
        UNICORN_LOG(LogTemp, Error, "UWorld 加载场景模型失败: %s", ModelPath.c_str());
        return false;
    }
    PrimaryMesh->UploadToGPU(RHI);

    Scene.Primitives.clear();
    Scene.PointLights.clear();
    BaseLightIntensities.clear();

    SceneBounds = PrimaryMesh->RenderData.LocalBounds;
    Scene.SceneBounds = SceneBounds;
    SceneCenter = (SceneBounds.Min + SceneBounds.Max) * 0.5f;
    SceneExtentX = SceneBounds.Max.X - SceneBounds.Min.X;
    SceneExtentY = SceneBounds.Max.Y - SceneBounds.Min.Y;
    SceneRadius = std::max(120.0f, (SceneBounds.Max - SceneBounds.Min).Size() * 0.5f);
    const float MaxHorizExtent = std::max(SceneExtentX, SceneExtentY);
    bIsLargeInterior = (MaxHorizExtent > 1500.0f) && (RequestedInstances == 1);
    GridSide = static_cast<uint32>(std::ceil(std::sqrt(static_cast<double>(RequestedInstances))));
    const float GridSpacing = std::max(300.0f, SceneExtentX * 1.15f);

    for (uint32 i = 0; i < RequestedInstances; ++i)
    {
        auto P = std::make_shared<FPrimitiveSceneProxy>();
        P->Name = PrimaryMesh->Name + "_" + std::to_string(i);
        P->Mesh = PrimaryMesh;
        if (RequestedInstances > 1)
        {
            const uint32 GX = i % GridSide;
            const uint32 GY = i / GridSide;
            const float OffsetX = (static_cast<float>(GX) - static_cast<float>(GridSide - 1) * 0.5f) * GridSpacing;
            const float OffsetY = (static_cast<float>(GY) - static_cast<float>(GridSide - 1) * 0.5f) * GridSpacing;
            P->LocalToWorld = FMatrix::Translation(FVector(OffsetX, OffsetY, 0.0f));
            P->PrevLocalToWorld = P->LocalToWorld;
        }
        Scene.Primitives.push_back(P);
        if (PhysicsScene)
        {
            FPhysicsBodyDesc BodyDesc;
            BodyDesc.InitialTransform = P->LocalToWorld;
            BodyDesc.BoxHalfExtents = (SceneBounds.Max - SceneBounds.Min) * 0.5f;
            BodyDesc.bIsStatic = true;
            PhysicsScene->AddBody(BodyDesc);
        }
    }

    Scene.DirectionalLight.Direction = bIsLargeInterior
        ? FVector(0.28f, 0.34f, -0.90f).GetSafeNormal()
        : FVector(0.62f, 0.38f, -0.68f).GetSafeNormal();
    Scene.DirectionalLight.Color = FVector(1.0f, 0.96f, 0.88f);
    Scene.DirectionalLight.Intensity = 5.2f;
    Scene.DirectionalLight.bEnabled = true;
    Scene.DirectionalLight.bCastShadow = true;

    Scene.PointLights.resize(RequestedLights);
    BaseLightIntensities.resize(RequestedLights);
    const float BaseIntensity = bIsLargeInterior
        ? std::clamp(16.0f / static_cast<float>(std::max(1u, RequestedLights)), 0.5f, 2.2f)
        : std::clamp(10.0f / static_cast<float>(std::max(1u, RequestedLights)), 0.35f, 1.6f);
    const float LightRadius = bIsLargeInterior
        ? std::max(380.0f, SceneExtentX * 0.24f)
        : std::max(220.0f, SceneRadius * 0.55f);

    for (uint32 i = 0; i < RequestedLights; ++i)
    {
        const float T = static_cast<float>(i) / static_cast<float>(std::max(1u, RequestedLights));
        FVector Col(1.0f, 1.0f, 1.0f);
        if (bIsLargeInterior)
        {
            const float WarmT = 0.5f + 0.5f * std::sin(T * 2.0f * UNICORN_PI * 2.0f);
            Col = FVector(1.0f, 0.70f + 0.18f * WarmT, 0.36f + 0.32f * WarmT);
        }
        else
        {
            const float Hue = std::fmod(T * 6.0f, 6.0f);
            const float X = 1.0f - std::abs(std::fmod(Hue, 2.0f) - 1.0f);
            if (Hue < 1.0f) Col = FVector(1.0f, X, 0.2f);
            else if (Hue < 2.0f) Col = FVector(X, 1.0f, 0.2f);
            else if (Hue < 3.0f) Col = FVector(0.2f, 1.0f, X);
            else if (Hue < 4.0f) Col = FVector(0.2f, X, 1.0f);
            else if (Hue < 5.0f) Col = FVector(X, 0.2f, 1.0f);
            else Col = FVector(1.0f, 0.2f, X);
        }
        Scene.PointLights[i] = { SceneCenter, LightRadius, Col, BaseIntensity, false, -1 };
        BaseLightIntensities[i] = BaseIntensity;
    }

    if (bIsLargeInterior)
    {
        DefaultCamera.Position = FVector(80.0f, -794.3f, 133.9f);
        DefaultCamera.YawDeg = 90.0f;   // Facing +Y down Sponza's main atrium corridor
        DefaultCamera.PitchDeg = 4.0f;
        DefaultCamera.MoveSpeed = 380.0f;
    }
    else
    {
        const float CamDistScale = (RequestedInstances > 1) ? static_cast<float>(GridSide) * 0.85f : 1.0f;
        DefaultCamera.Position = SceneCenter + FVector(-SceneRadius * 1.15f * CamDistScale, -SceneRadius * 0.65f * CamDistScale, SceneRadius * 0.62f * CamDistScale);
        const FVector ToCenter = (SceneCenter - DefaultCamera.Position).GetSafeNormal();
        DefaultCamera.YawDeg = std::atan2(ToCenter.Y, ToCenter.X) * (180.0f / UNICORN_PI);
        DefaultCamera.PitchDeg = std::asin(std::clamp(ToCenter.Z, -0.99f, 0.99f)) * (180.0f / UNICORN_PI);
        DefaultCamera.MoveSpeed = std::max(150.0f, SceneRadius * 0.85f);
    }
    DefaultCamera.FovDeg = 52.0f;
    DefaultCamera.NearZ = 10.0f;
    DefaultCamera.FarZ = 12000.0f;
    Camera = DefaultCamera;
    bHasPrevViewProj = false;

    BuildDefaultSceneGraph();
    UpdateSceneGraphAndSyncScene(0.0f);
    return true;
}

void UWorld::BuildDefaultSceneGraph()
{
    Nodes.clear();
    NextNodeId = 1;
    UserLightCounter = 1;

    // 1. Camera (root, non-removable)
    if (FSceneNode* CamNode = CreateNode("主摄像机", ESceneNodeType::Camera, 0))
    {
        CameraNodeId = CamNode->Id;
        CamNode->bRemovable = false;
        CamNode->Transform.Position = Camera.Position;
        CamNode->Transform.Rotation = FRotator(Camera.PitchDeg, Camera.YawDeg, 0.0f);
    }

    // 2. Environment & GI (root, non-removable)
    if (FSceneNode* EnvNode = CreateNode("渲染环境与全局光照", ESceneNodeType::PostProcessAndGI, 0))
    {
        EnvironmentNodeId = EnvNode->Id;
        EnvNode->bRemovable = false;
    }

    // 3. Lights folder
    if (FSceneNode* LightsFolder = CreateNode("光照", ESceneNodeType::Folder, 0))
    {
        RootLightsFolderId = LightsFolder->Id;
        LightsFolder->bRemovable = false;

        if (FSceneNode* Sun = CreateNode("主方向光 (太阳)", ESceneNodeType::DirectionalLight, RootLightsFolderId))
        {
            PrimarySunNodeId = Sun->Id;
            Sun->Transform.Position = FVector(SceneCenter.X, SceneCenter.Y, SceneBounds.Max.Z + 120.0f);
            Sun->Transform.Rotation = DirectionToRotator(Scene.DirectionalLight.Direction);
            Sun->LightColor = Scene.DirectionalLight.Color;
            Sun->LightIntensity = Scene.DirectionalLight.Intensity;
            Sun->bCastShadow = true;
        }

        for (size_t i = 0; i < Scene.PointLights.size(); ++i)
        {
            char Buf[64]{};
            std::snprintf(Buf, sizeof(Buf), "点光源_%02zu", i + 1);
            if (FSceneNode* PL = CreateNode(Buf, ESceneNodeType::PointLight, RootLightsFolderId))
            {
                PL->LightColor = Scene.PointLights[i].Color;
                PL->LightIntensity = Scene.PointLights[i].Intensity;
                PL->LightRadius = Scene.PointLights[i].Radius;
                PL->bCastShadow = Scene.PointLights[i].bCastShadow;
                PL->bOrbitAnimation = true;
                PL->OrbitIndex = static_cast<uint32>(i);
            }
        }
    }

    // 4. Meshes folder
    if (FSceneNode* MeshesFolder = CreateNode("场景几何体", ESceneNodeType::Folder, 0))
    {
        RootMeshesFolderId = MeshesFolder->Id;
        MeshesFolder->bRemovable = false;
        for (size_t i = 0; i < Scene.Primitives.size(); ++i)
        {
            const auto& P = Scene.Primitives[i];
            if (!P) continue;
            if (FSceneNode* M = CreateNode(P->Name, ESceneNodeType::StaticMesh, RootMeshesFolderId))
            {
                M->PrimitiveIndex = static_cast<int32>(i);
                M->bCastShadow = P->bCastShadow;
                M->bEnabled = P->bVisible;
                M->bRemovable = (i != 0);
                M->Transform.SetFromMatrix(P->LocalToWorld);
            }
        }
    }

    // 5. Seed a default Transform animation sequence gliding 点光源_01 through the atrium
    AnimationSequence = FAnimationSequence{};
    for (const auto& N : Nodes)
    {
        if (N && N->Type == ESceneNodeType::PointLight && N->Name == "点光源_01")
        {
            N->bOrbitAnimation = false;
            const float BaseZ = SceneBounds.Min.Z + (bIsLargeInterior ? 240.0f : SceneRadius * 0.45f);
            FTransformTrack* Track = AnimationSequence.FindOrAddTrack(N->Id, N->Name);
            const float Times[4] = { 0.0f, 3.3f, 6.6f, 10.0f };
            for (int k = 0; k < 4; ++k)
            {
                FTransformComponent T;
                const float Alpha = static_cast<float>(k) / 3.0f;
                if (SceneExtentY > SceneExtentX)
                {
                    T.Position = FVector(
                        SceneCenter.X + ((k % 2 == 0) ? -120.0f : 120.0f),
                        SceneCenter.Y + (Alpha - 0.5f) * SceneExtentY * 0.68f,
                        BaseZ + ((k == 1 || k == 2) ? 140.0f : 0.0f));
                }
                else
                {
                    T.Position = FVector(
                        SceneCenter.X + (Alpha - 0.5f) * SceneExtentX * 0.68f,
                        SceneCenter.Y + ((k % 2 == 0) ? -120.0f : 120.0f),
                        BaseZ + ((k == 1 || k == 2) ? 140.0f : 0.0f));
                }
                T.Rotation = FRotator(0.0f, Alpha * 180.0f, 0.0f);
                T.Scale = FVector::OneVector();
                Track->AddOrUpdateKeyframe(Times[k], T, EKeyInterpMode::SmoothStep);
            }
            N->Transform = Track->Evaluate(0.0f);
            break;
        }
    }
}

FSceneNode* UWorld::FindNode(uint64 NodeId)
{
    if (NodeId == 0) return nullptr;
    for (const auto& N : Nodes)
    {
        if (N && N->Id == NodeId) return N.get();
    }
    return nullptr;
}

const FSceneNode* UWorld::FindNode(uint64 NodeId) const
{
    if (NodeId == 0) return nullptr;
    for (const auto& N : Nodes)
    {
        if (N && N->Id == NodeId) return N.get();
    }
    return nullptr;
}

TArray<FSceneNode*> UWorld::GetRootNodes() const
{
    TArray<FSceneNode*> Roots;
    for (const auto& N : Nodes)
    {
        if (N && N->ParentId == 0) Roots.push_back(N.get());
    }
    return Roots;
}

FSceneNode* UWorld::CreateNode(const FString& Name, ESceneNodeType Type, uint64 ParentId)
{
    auto Node = std::make_shared<FSceneNode>();
    Node->Id = NextNodeId++;
    Node->Name = Name;
    Node->Type = Type;
    Node->ParentId = 0;
    Nodes.push_back(Node);

    if (ParentId != 0)
    {
        if (FSceneNode* Parent = FindNode(ParentId))
        {
            Node->ParentId = ParentId;
            Parent->ChildIds.push_back(Node->Id);
        }
    }
    return Node.get();
}

FSceneNode* UWorld::AddPointLightNode(const FVector& WorldPos, uint64 ParentId, bool bCastShadow)
{
    if (ParentId == 0) ParentId = RootLightsFolderId;
    char Buf[64]{};
    std::snprintf(Buf, sizeof(Buf), "新增点光源_%02u", UserLightCounter++);
    FSceneNode* PL = CreateNode(Buf, ESceneNodeType::PointLight, ParentId);
    if (!PL) return nullptr;
    PL->LightColor = FVector(1.0f, 0.88f, 0.68f);
    PL->LightIntensity = bIsLargeInterior ? 3.2f : 2.5f;
    PL->LightRadius = bIsLargeInterior ? 520.0f : 380.0f;
    PL->bCastShadow = bCastShadow;
    PL->bOrbitAnimation = false;
    PL->bRemovable = true;
    const FMatrix ParentInv = GetParentWorldMatrix(PL->Id).Inverted();
    PL->Transform.Position = ParentInv.TransformPosition(WorldPos);
    PL->WorldMatrix = GetParentWorldMatrix(PL->Id) * PL->Transform.LocalMatrix();
    return PL;
}

FSceneNode* UWorld::AddDirectionalLightNode(uint64 ParentId)
{
    if (ParentId == 0) ParentId = RootLightsFolderId;
    char Buf[64]{};
    std::snprintf(Buf, sizeof(Buf), "新增方向光_%02u", UserLightCounter++);
    FSceneNode* DL = CreateNode(Buf, ESceneNodeType::DirectionalLight, ParentId);
    if (!DL) return nullptr;
    DL->Transform.Position = SceneCenter + FVector(0.0f, 0.0f, 260.0f);
    DL->Transform.Rotation = FRotator(-50.0f, 40.0f, 0.0f);
    DL->LightColor = FVector(0.88f, 0.94f, 1.0f);
    DL->LightIntensity = 2.0f;
    DL->bCastShadow = false;
    DL->bRemovable = true;
    return DL;
}

FSceneNode* UWorld::DuplicateNode(uint64 NodeId)
{
    const FSceneNode* Src = FindNode(NodeId);
    if (!Src || Src->Type == ESceneNodeType::Camera || Src->Type == ESceneNodeType::PostProcessAndGI)
    {
        return nullptr;
    }
    FSceneNode* Copy = CreateNode(Src->Name + "_副本", Src->Type, Src->ParentId);
    if (!Copy) return nullptr;
    Copy->bEnabled = Src->bEnabled;
    Copy->bRemovable = true;
    Copy->Transform = Src->Transform;
    Copy->Transform.Position = Copy->Transform.Position + FVector(40.0f, 0.0f, 0.0f);
    Copy->LightColor = Src->LightColor;
    Copy->LightIntensity = Src->LightIntensity;
    Copy->LightRadius = Src->LightRadius;
    Copy->bCastShadow = Src->bCastShadow;
    Copy->bOrbitAnimation = false;
    Copy->PrimitiveIndex = -1; // Only duplicate transform/light nodes without duplicating GPU mesh buffers
    if (Src->Type == ESceneNodeType::StaticMesh)
    {
        Copy->Type = ESceneNodeType::Folder;
    }
    return Copy;
}

void UWorld::DetachFromParent(FSceneNode& Node)
{
    if (Node.ParentId == 0) return;
    if (FSceneNode* OldParent = FindNode(Node.ParentId))
    {
        auto& C = OldParent->ChildIds;
        C.erase(std::remove(C.begin(), C.end(), Node.Id), C.end());
    }
    Node.ParentId = 0;
}

void UWorld::DeleteSubtreeRecursive(uint64 NodeId)
{
    FSceneNode* Node = FindNode(NodeId);
    if (!Node) return;
    TArray<uint64> ChildrenCopy = Node->ChildIds;
    for (uint64 ChildId : ChildrenCopy)
    {
        DeleteSubtreeRecursive(ChildId);
    }
    DetachFromParent(*Node);
    AnimationSequence.RemoveTrack(NodeId);
    Nodes.erase(std::remove_if(Nodes.begin(), Nodes.end(),
        [NodeId](const TSharedPtr<FSceneNode>& P) { return !P || P->Id == NodeId; }), Nodes.end());
}

bool UWorld::DeleteNode(uint64 NodeId)
{
    FSceneNode* Node = FindNode(NodeId);
    if (!Node || !Node->bRemovable)
    {
        return false;
    }
    DeleteSubtreeRecursive(NodeId);
    return true;
}

bool UWorld::IsDescendantOf(uint64 CandidateId, uint64 AncestorId) const
{
    uint64 Cur = CandidateId;
    uint32 Guard = 0;
    while (Cur != 0 && Guard++ < 256)
    {
        if (Cur == AncestorId) return true;
        const FSceneNode* N = FindNode(Cur);
        Cur = N ? N->ParentId : 0;
    }
    return false;
}

bool UWorld::ReparentNode(uint64 NodeId, uint64 NewParentId)
{
    if (NodeId == NewParentId) return false;
    FSceneNode* Node = FindNode(NodeId);
    if (!Node) return false;
    if (NewParentId != 0 && (!FindNode(NewParentId) || IsDescendantOf(NewParentId, NodeId)))
    {
        return false;
    }
    const FMatrix OldWorld = Node->WorldMatrix;
    DetachFromParent(*Node);
    if (NewParentId != 0)
    {
        FSceneNode* NewParent = FindNode(NewParentId);
        Node->ParentId = NewParentId;
        NewParent->ChildIds.push_back(NodeId);
        const FMatrix Local = NewParent->WorldMatrix.Inverted() * OldWorld;
        Node->Transform.SetFromMatrix(Local);
    }
    else
    {
        Node->Transform.SetFromMatrix(OldWorld);
    }
    return true;
}

FMatrix UWorld::GetParentWorldMatrix(uint64 NodeId) const
{
    const FSceneNode* N = FindNode(NodeId);
    if (!N || N->ParentId == 0) return FMatrix::Identity();
    const FSceneNode* P = FindNode(N->ParentId);
    return P ? P->WorldMatrix : FMatrix::Identity();
}

void UWorld::SyncCameraToNode()
{
    if (FSceneNode* CamNode = FindNode(CameraNodeId))
    {
        CamNode->Transform.Position = Camera.Position;
        CamNode->Transform.Rotation = FRotator(Camera.PitchDeg, Camera.YawDeg, 0.0f);
    }
}

void UWorld::ResetCameraToDefault()
{
    Camera = DefaultCamera;
    SyncCameraToNode();
    bHasPrevViewProj = false;
}

void UWorld::UpdateNodeWorldRecursive(uint64 NodeId, const FMatrix& ParentWorld, float TimeSec)
{
    FSceneNode* Node = FindNode(NodeId);
    if (!Node) return;

    // Optional procedural orbit animation on default point lights
    if (Node->Type == ESceneNodeType::PointLight && Node->bOrbitAnimation && bAnimatePointLights)
    {
        const float SceneSpan = std::max(1.0f, static_cast<float>(GridSide));
        const float Fi = static_cast<float>(Node->OrbitIndex);
        const float Total = static_cast<float>(std::max<uint32>(1u, RequestedLights));
        FVector WorldPos = Node->Transform.Position;
        if (bIsLargeInterior)
        {
            const float T = Fi / Total;
            float XPos = SceneCenter.X;
            float YPos = SceneCenter.Y;
            if (SceneExtentY > SceneExtentX)
            {
                YPos = SceneCenter.Y + (T - 0.5f) * SceneExtentY * 0.78f;
                XPos = SceneCenter.X + std::sin(TimeSec * 0.8f + Fi * 1.1f) * SceneExtentX * 0.22f;
            }
            else
            {
                XPos = SceneCenter.X + (T - 0.5f) * SceneExtentX * 0.78f;
                YPos = SceneCenter.Y + std::sin(TimeSec * 0.8f + Fi * 1.1f) * SceneExtentY * 0.22f;
            }
            const float ZPos = SceneBounds.Min.Z + 220.0f + ((Node->OrbitIndex % 2 == 0) ? 0.0f : 320.0f) + std::sin(TimeSec * 1.5f + Fi) * 35.0f;
            WorldPos = FVector(XPos, YPos, ZPos);
        }
        else
        {
            const float RingT = static_cast<float>(Node->OrbitIndex % 4) * 0.22f + 0.35f;
            const float OrbitR = SceneRadius * SceneSpan * RingT * 0.72f;
            const float Speed = 0.55f + static_cast<float>(Node->OrbitIndex % 3) * 0.22f;
            const float Angle = TimeSec * Speed + Fi * (2.0f * UNICORN_PI / Total);
            WorldPos = SceneCenter + FVector(
                std::cos(Angle) * OrbitR,
                std::sin(Angle) * OrbitR,
                SceneRadius * 0.28f + std::sin(TimeSec * 1.6f + Fi * 0.7f) * 55.0f);
        }
        Node->Transform.Position = ParentWorld.Inverted().TransformPosition(WorldPos);
    }

    Node->WorldMatrix = ParentWorld * Node->Transform.LocalMatrix();

    for (uint64 ChildId : Node->ChildIds)
    {
        UpdateNodeWorldRecursive(ChildId, Node->WorldMatrix, TimeSec);
    }
}

void UWorld::UpdateSceneGraphAndSyncScene(float TimeSec)
{
    for (FSceneNode* Root : GetRootNodes())
    {
        UpdateNodeWorldRecursive(Root->Id, FMatrix::Identity(), TimeSec);
    }

    // Sync Camera node <-> Camera state (if user edited Camera node in Details/Gizmo)
    if (const FSceneNode* CamNode = FindNode(CameraNodeId))
    {
        Camera.Position = TransformPositionFromMatrix(CamNode->WorldMatrix);
        Camera.YawDeg = CamNode->Transform.Rotation.Yaw;
        Camera.PitchDeg = std::clamp(CamNode->Transform.Rotation.Pitch, -85.0f, 85.0f);
    }

    // Reset directional light to disabled until an enabled DirectionalLight node populates it
    Scene.DirectionalLight.bEnabled = false;
    Scene.DirectionalLight.bCastShadow = false;
    Scene.DirectionalLight.Intensity = 0.0f;
    bool bSetSun = false;

    Scene.PointLights.clear();

    // Helper checks effective enable state walking ancestors
    auto IsEffectivelyEnabled = [this](const FSceneNode* N) -> bool
    {
        uint32 Guard = 0;
        while (N && Guard++ < 256)
        {
            if (!N->bEnabled) return false;
            N = (N->ParentId != 0) ? FindNode(N->ParentId) : nullptr;
        }
        return true;
    };

    for (const auto& N : Nodes)
    {
        if (!N) continue;
        const bool bActive = IsEffectivelyEnabled(N.get());

        if (N->Type == ESceneNodeType::DirectionalLight && bActive && !bSetSun)
        {
            bSetSun = true;
            Scene.DirectionalLight.bEnabled = true;
            Scene.DirectionalLight.bCastShadow = N->bCastShadow;
            Scene.DirectionalLight.Color = N->LightColor;
            Scene.DirectionalLight.Intensity = N->LightIntensity;
            const FVector WorldFwd = N->WorldMatrix.TransformVector(FVector::ForwardVector()).GetSafeNormal();
            Scene.DirectionalLight.Direction = (WorldFwd.SizeSquared() > 1e-4f) ? WorldFwd : FVector(0.28f, 0.34f, -0.90f).GetSafeNormal();
        }
        else if (N->Type == ESceneNodeType::PointLight && bActive)
        {
            FPointLightData PL;
            PL.Position = TransformPositionFromMatrix(N->WorldMatrix);
            PL.Radius = std::max(10.0f, N->LightRadius);
            PL.Color = N->LightColor;
            PL.Intensity = std::max(0.0f, N->LightIntensity * PointLightIntensityScale);
            PL.bCastShadow = N->bCastShadow;
            PL.ShadowSlot = -1;
            Scene.PointLights.push_back(PL);
        }
        else if (N->Type == ESceneNodeType::StaticMesh && N->PrimitiveIndex >= 0 &&
                 static_cast<size_t>(N->PrimitiveIndex) < Scene.Primitives.size())
        {
            auto& Proxy = Scene.Primitives[static_cast<size_t>(N->PrimitiveIndex)];
            if (Proxy)
            {
                Proxy->PrevLocalToWorld = Proxy->LocalToWorld;
                Proxy->LocalToWorld = N->WorldMatrix;
                Proxy->bVisible = bActive;
                Proxy->bCastShadow = N->bCastShadow;
            }
        }
    }
}

void UWorld::Tick(float DeltaSec, float TimeSec)
{
    if (PhysicsScene && DeltaSec > 0.0f)
    {
        PhysicsScene->StepSimulation(DeltaSec);
    }
    if (AnimationSequence.bPlaying)
    {
        AnimationSequence.AdvanceAndEvaluate(*this, DeltaSec);
    }
    UpdateSceneGraphAndSyncScene(TimeSec);
}

FSceneView UWorld::BuildSceneView(const FIntPoint& ViewportSize, float TimeSec)
{
    const float W = static_cast<float>(std::max(1, ViewportSize.X));
    const float H = static_cast<float>(std::max(1, ViewportSize.Y));
    const float Aspect = W / H;

    const float YawRad = DegreesToRadians(Camera.YawDeg);
    const float PitchRad = DegreesToRadians(Camera.PitchDeg);
    const FVector Fwd(
        std::cos(PitchRad) * std::cos(YawRad),
        std::cos(PitchRad) * std::sin(YawRad),
        std::sin(PitchRad));

    FSceneView View;
    View.ViewportSize = { std::max(1, ViewportSize.X), std::max(1, ViewportSize.Y) };
    View.CameraPosition = Camera.Position;
    View.NearZ = std::max(1.0f, Camera.NearZ);
    View.FarZ = std::max(View.NearZ + 100.0f, Camera.FarZ);
    View.ViewMatrix = FMatrix::LookAtLH(Camera.Position, Camera.Position + Fwd * 100.0f, FVector::UpVector());
    View.ProjMatrix = FMatrix::PerspectiveReversedZ(DegreesToRadians(Camera.FovDeg), Aspect, View.NearZ);
    View.ViewProjMatrix = View.ProjMatrix * View.ViewMatrix;
    View.InvViewProjMatrix = View.ViewProjMatrix.Inverted();
    View.PrevViewProjMatrix = bHasPrevViewProj ? PrevViewProj : View.ViewProjMatrix;
    View.TimeSeconds = TimeSec;
    PrevViewProj = View.ViewProjMatrix;
    bHasPrevViewProj = true;
    return View;
}

TSharedPtr<UWorld> UWorld::CloneForPIE() const
{
    auto Copy = std::make_shared<UWorld>();
    Copy->Camera = Camera;
    Copy->DefaultCamera = DefaultCamera;
    Copy->SceneBounds = SceneBounds;
    Copy->Scene.SceneBounds = SceneBounds;
    Copy->SceneCenter = SceneCenter;
    Copy->SceneExtentX = SceneExtentX;
    Copy->SceneExtentY = SceneExtentY;
    Copy->SceneRadius = SceneRadius;
    Copy->GridSide = GridSide;
    Copy->RequestedInstances = RequestedInstances;
    Copy->RequestedLights = RequestedLights;
    Copy->PointLightIntensityScale = PointLightIntensityScale;
    Copy->bEnablePointLights = bEnablePointLights;
    Copy->bIsLargeInterior = bIsLargeInterior;
    Copy->bAnimatePointLights = true;
    Copy->LoadedModelPath = LoadedModelPath;
    Copy->PrimaryMesh = PrimaryMesh;
    Copy->BaseLightIntensities = BaseLightIntensities;
    Copy->NextNodeId = NextNodeId;
    Copy->RootLightsFolderId = RootLightsFolderId;
    Copy->RootMeshesFolderId = RootMeshesFolderId;
    Copy->CameraNodeId = CameraNodeId;
    Copy->EnvironmentNodeId = EnvironmentNodeId;
    Copy->PrimarySunNodeId = PrimarySunNodeId;
    Copy->UserLightCounter = UserLightCounter;
    Copy->AnimationSequence = AnimationSequence;
    Copy->AnimationSequence.CurrentTime = 0.0f;
    Copy->AnimationSequence.bPlaying = !Copy->AnimationSequence.Tracks.empty();
    Copy->Nodes.reserve(Nodes.size());
    for (const auto& N : Nodes)
    {
        if (!N) continue;
        Copy->Nodes.push_back(std::make_shared<FSceneNode>(*N));
    }
    Copy->Scene.DirectionalLight = Scene.DirectionalLight;
    Copy->Scene.PointLights = Scene.PointLights;
    Copy->Scene.Primitives.reserve(Scene.Primitives.size());
    for (const auto& P : Scene.Primitives)
    {
        if (!P) continue;
        Copy->Scene.Primitives.push_back(std::make_shared<FPrimitiveSceneProxy>(*P));
    }
    return Copy;
}

void UWorld::ClearGPUResources()
{
    Scene.Primitives.clear();
    Nodes.clear();
    PrimaryMesh.reset();
}
