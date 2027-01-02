#include "World.h"
#include "DemoSceneHelpers.h"
#include "AssetArchive.h"
#include "DynamicRHI.h"
#include "Misc/Paths.h"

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

bool UWorld::PrepareStaticMeshSceneCPU(
    const FString& ModelPath,
    uint32 InstanceCount,
    uint32 LightCount,
    const FString& CacheDirOverride,
    FSceneImportProgress* Progress)
{
    LoadedModelPath = ModelPath;
    RequestedInstances = std::max(1u, InstanceCount);
    RequestedLights = std::clamp(LightCount, 0u, 1024u);

    FAssetImportOptions ImportOpts;
    ImportOpts.bConvertToUECoords = true;
    ImportOpts.UniformScale = 100.0f;
    ImportOpts.bGenerateLODs = true;
    ImportOpts.bBuildMeshlets = true;
    ImportOpts.Progress = Progress;

    FString EffectiveCacheDir = CacheDirOverride;
    if (EffectiveCacheDir.empty())
    {
        if (!SceneDirectory.empty())
        {
            EffectiveCacheDir = FPaths::SceneAssetCacheDir(SceneDirectory);
        }
        else
        {
            const std::filesystem::path MP(ModelPath);
            EffectiveCacheDir = MP.has_parent_path()
                ? FPaths::SceneAssetCacheDir(MP.parent_path().generic_string())
                : FPaths::AssetCacheDir();
        }
    }

    PrimaryMesh = FAssetArchive::LoadOrCookStaticMesh(ModelPath, ImportOpts, EffectiveCacheDir);
    if (Progress && Progress->IsCancelled())
    {
        return false;
    }
    if (!PrimaryMesh || !PrimaryMesh->IsValid())
    {
        UNICORN_LOG(LogTemp, Error, "UWorld 加载场景模型失败: %s", ModelPath.c_str());
        return false;
    }

    PrimaryMesh->DecodeTexturesCPU(Progress);
    if (Progress && Progress->IsCancelled())
    {
        return false;
    }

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
    bPendingTemporalReset = true;

    BuildDefaultSceneGraph();
    UpdateSceneGraphAndSyncScene(0.0f);
    return true;
}

void UWorld::BeginCommitToGPU(FDynamicRHI& RHI, FSceneImportProgress* Progress)
{
    if (PrimaryMesh && PrimaryMesh->IsValid())
    {
        PrimaryMesh->BeginGPUUpload(RHI, Progress);
    }
    else if (Progress)
    {
        Progress->SkipStage(ESceneImportStage::UploadingToGPU, "无网格需上传");
    }
    for (const auto& AuxMesh : AuxiliaryMeshes)
    {
        if (AuxMesh && AuxMesh->IsValid())
        {
            AuxMesh->BeginGPUUpload(RHI, nullptr);
        }
    }
}

bool UWorld::StepCommitToGPU(FDynamicRHI& RHI, double BudgetMs, FSceneImportProgress* Progress)
{
    bool bAllDone = true;
    if (PrimaryMesh && PrimaryMesh->IsValid())
    {
        bAllDone = PrimaryMesh->StepGPUUpload(RHI, BudgetMs, Progress) && bAllDone;
    }
    for (const auto& AuxMesh : AuxiliaryMeshes)
    {
        if (AuxMesh && AuxMesh->IsValid())
        {
            bAllDone = AuxMesh->StepGPUUpload(RHI, BudgetMs, nullptr) && bAllDone;
        }
    }
    return bAllDone;
}

void UWorld::CommitToGPU(FDynamicRHI& RHI, FSceneImportProgress* Progress)
{
    if (PrimaryMesh && PrimaryMesh->IsValid())
    {
        PrimaryMesh->UploadToGPU(RHI, Progress);
    }
    for (const auto& AuxMesh : AuxiliaryMeshes)
    {
        if (AuxMesh && AuxMesh->IsValid())
        {
            AuxMesh->UploadToGPU(RHI, nullptr);
        }
    }
}

bool UWorld::LoadStaticMeshScene(
    const FString& ModelPath,
    uint32 InstanceCount,
    uint32 LightCount,
    FDynamicRHI& RHI,
    const FString& CacheDirOverride)
{
    if (!PrepareStaticMeshSceneCPU(ModelPath, InstanceCount, LightCount, CacheDirOverride, nullptr))
    {
        return false;
    }
    CommitToGPU(RHI, nullptr);
    return true;
}

void UWorld::BuildDefaultSceneGraph()
{
    Nodes.clear();
    NextNodeId = 1;
    UserLightCounter = 1;
    UserEffectCounter = 1;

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

    // 2b. Sky Atmosphere & Volumetric Clouds (root, toggleable)
    if (FSceneNode* SkyNode = CreateNode("大气与体积云", ESceneNodeType::SkyAtmosphere, 0))
    {
        SkyAtmosphereNodeId = SkyNode->Id;
        SkyNode->bRemovable = true;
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

    // 4b. Effects & Billboards folder
    if (FSceneNode* EffectsFolder = CreateNode("特效与公告牌", ESceneNodeType::Folder, 0))
    {
        RootEffectsFolderId = EffectsFolder->Id;
        EffectsFolder->bRemovable = false;
        // Skip procedural demo robot/props when importing a real skeletal asset so only the real asset renders
        if (!PrimaryMesh || !PrimaryMesh->HasSkeleton())
        {
            FDemoSceneHelpers::PopulateDefaultDemoEffects(*this);
        }
    }

    // 4c. Auto-route imported skeletal mesh assets (zero C++ changes needed to play glTF/FBX animations)
    FSceneNode* AutoSkelAssetNode = nullptr;
    if (PrimaryMesh && PrimaryMesh->HasSkeleton())
    {
        if (FSceneNode* SkAsset = CreateNode(PrimaryMesh->Name + " (骨骼资产)", ESceneNodeType::SkeletalMesh, RootEffectsFolderId))
        {
            SkAsset->SkelMesh = PrimaryMesh;
            SkAsset->SkelClipIndex = (PrimaryMesh->RenderData.Skeleton.GetClipCount() > 1) ? 1u : 0u;
            SkAsset->SkelAnimSpeed = 1.0f;
            SkAsset->SkelAnimMode = ESkeletalAnimMode::Sequencer;
            SkAsset->SkelStateMachine = FAnimStateMachine::CreateDefaultForSkeleton(PrimaryMesh->RenderData.Skeleton);
            SkAsset->bRemovable = true;
            AutoSkelAssetNode = SkAsset;
        }
        for (const auto& N : Nodes)
        {
            if (N && N->Type == ESceneNodeType::StaticMesh && N->PrimitiveIndex == 0)
            {
                N->bEnabled = false;
            }
        }
    }

    // 5. Bake all default point light animations into the Animation Sequence so every moving node has a visible track
    AnimationSequence = FAnimationSequence{};
    AnimationSequence.Duration = 10.0f;
    AnimationSequence.bLoop = true;
    AnimationSequence.bPlaying = true;
    DefaultBgmRelativePath = BgmRelativePath;
    AnimationSequences.clear();
    AnimationSequences.push_back(AnimationSequence);
    ActiveSequenceIndex = 0;
    if (AutoSkelAssetNode && PrimaryMesh && PrimaryMesh->HasSkeleton())
    {
        const uint32 ClipCount = PrimaryMesh->RenderData.Skeleton.GetClipCount();
        if (ClipCount > 0)
        {
            FSkeletalAnimTrack* SkTr = AnimationSequence.FindOrAddSkeletalTrack(AutoSkelAssetNode->Id, AutoSkelAssetNode->Name);
            if (SkTr)
            {
                if (ClipCount >= 3)
                {
                    SkTr->AddSection({ 0.0f, 3.5f, 0u, 1.0f, true, 0.0f });
                    SkTr->AddSection({ 3.0f, 6.8f, 1u, 1.0f, true, 0.0f });
                    SkTr->AddSection({ 6.3f, 10.0f, 2u, 1.0f, true, 0.0f });
                }
                else if (ClipCount == 2)
                {
                    SkTr->AddSection({ 0.0f, 5.3f, 0u, 1.0f, true, 0.0f });
                    SkTr->AddSection({ 4.7f, 10.0f, 1u, 1.0f, true, 0.0f });
                }
                else
                {
                    SkTr->AddSection({ 0.0f, 10.0f, 0u, 1.0f, true, 0.0f });
                }
            }
            AnimationSequence.EvaluateAndApply(*this, 0.0f);
        }
    }
    const uint32 TotalLights = static_cast<uint32>(Scene.PointLights.size());
    for (uint32 i = 0; i < TotalLights; ++i)
    {
        char Buf[64]{};
        std::snprintf(Buf, sizeof(Buf), "点光源_%02u", i + 1);
        for (const auto& N : Nodes)
        {
            if (N && N->Type == ESceneNodeType::PointLight && N->Name == Buf)
            {
                BakeDefaultLightTrack(*N, i, TotalLights);
                break;
            }
        }
    }
}

void UWorld::BakeDefaultLightTrack(FSceneNode& Node, uint32 Index, uint32 Total)
{
    FDemoSceneHelpers::BakeDefaultLightTrack(*this, Node, Index, Total);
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

FSceneNode* UWorld::AddSkyAtmosphereNode(uint64 ParentId)
{
    char Buf[64]{};
    std::snprintf(Buf, sizeof(Buf), "大气与体积云_%02u", UserEffectCounter++);
    FSceneNode* Sky = CreateNode(Buf, ESceneNodeType::SkyAtmosphere, ParentId);
    if (!Sky) return nullptr;
    Sky->bRemovable = true;
    SkyAtmosphereNodeId = Sky->Id;
    return Sky;
}

FSceneNode* UWorld::AddParticleEmitterNode(const FVector& WorldPos, uint64 ParentId)
{
    if (ParentId == 0) ParentId = RootEffectsFolderId;
    char Buf[64]{};
    std::snprintf(Buf, sizeof(Buf), "粒子发射器_%02u", UserEffectCounter++);
    FSceneNode* Em = CreateNode(Buf, ESceneNodeType::ParticleEmitter, ParentId);
    if (!Em) return nullptr;
    const FMatrix ParentInv = GetParentWorldMatrix(Em->Id).Inverted();
    Em->Transform.Position = ParentInv.TransformPosition(WorldPos);
    Em->WorldMatrix = GetParentWorldMatrix(Em->Id) * Em->Transform.LocalMatrix();
    Em->ParticleSpawnExtent = FVector(220.0f, 220.0f, 180.0f);
    Em->ParticleCount = 512;
    Em->ParticleEmission = 2.0f;
    Em->ParticleSizeScale = 1.0f;
    Em->ParticleSimSpeed = 1.0f;
    Em->ParticleSoftFadeCm = 35.0f;
    Em->bRemovable = true;
    return Em;
}

FSceneNode* UWorld::AddBillboardNode(const FVector& WorldPos, uint64 ParentId, EBillboardStyle Style)
{
    if (ParentId == 0) ParentId = RootEffectsFolderId;
    char Buf[64]{};
    std::snprintf(Buf, sizeof(Buf), "公告牌_%02u", UserEffectCounter++);
    FSceneNode* BB = CreateNode(Buf, ESceneNodeType::Billboard, ParentId);
    if (!BB) return nullptr;
    const FMatrix ParentInv = GetParentWorldMatrix(BB->Id).Inverted();
    BB->Transform.Position = ParentInv.TransformPosition(WorldPos);
    BB->WorldMatrix = GetParentWorldMatrix(BB->Id) * BB->Transform.LocalMatrix();
    BB->BillboardStyle = Style;
    BB->BillboardSize = FVector2D(64.0f, 64.0f);
    BB->BillboardColor = (Style == EBillboardStyle::RingBeacon) ? FVector(1.0f, 0.78f, 0.30f) : FVector(0.35f, 0.85f, 1.0f);
    BB->BillboardIntensity = 2.5f;
    BB->BillboardSoftFadeCm = 25.0f;
    BB->bRemovable = true;
    return BB;
}

FSceneNode* UWorld::AddDecalNode(const FVector& WorldPos, uint64 ParentId, EDecalStyle Style)
{
    if (ParentId == 0) ParentId = RootEffectsFolderId;
    char Buf[64]{};
    std::snprintf(Buf, sizeof(Buf), "贴花_%02u", UserEffectCounter++);
    FSceneNode* D = CreateNode(Buf, ESceneNodeType::Decal, ParentId);
    if (!D) return nullptr;
    const FMatrix ParentInv = GetParentWorldMatrix(D->Id).Inverted();
    D->Transform.Position = ParentInv.TransformPosition(WorldPos);
    D->WorldMatrix = GetParentWorldMatrix(D->Id) * D->Transform.LocalMatrix();
    D->DecalStyle = Style;
    D->DecalHalfExtents = FVector(120.0f, 120.0f, 60.0f);
    D->DecalColor = (Style == EDecalStyle::WetPuddle) ? FVector(0.18f, 0.22f, 0.28f) : FVector(0.95f, 0.72f, 0.25f);
    D->DecalOpacity = (Style == EDecalStyle::WetPuddle) ? 0.65f : 0.85f;
    D->DecalRoughness = (Style == EDecalStyle::WetPuddle) ? 0.06f : 0.25f;
    D->bRemovable = true;
    return D;
}

FSceneNode* UWorld::AddTranslucentNode(const FVector& WorldPos, uint64 ParentId, ETranslucentShape Shape)
{
    if (ParentId == 0) ParentId = RootEffectsFolderId;
    char Buf[64]{};
    std::snprintf(Buf, sizeof(Buf), "半透明物体_%02u", UserEffectCounter++);
    FSceneNode* T = CreateNode(Buf, ESceneNodeType::TranslucentMesh, ParentId);
    if (!T) return nullptr;
    const FMatrix ParentInv = GetParentWorldMatrix(T->Id).Inverted();
    T->Transform.Position = ParentInv.TransformPosition(WorldPos);
    T->WorldMatrix = GetParentWorldMatrix(T->Id) * T->Transform.LocalMatrix();
    T->TranslucentShape = Shape;
    T->TranslucentColor = (Shape == ETranslucentShape::GlassPanel) ? FVector(1.0f, 0.68f, 0.28f) : FVector(0.32f, 0.84f, 1.0f);
    T->TranslucentOpacity = 0.38f;
    T->TranslucentRoughness = 0.08f;
    T->TranslucentIOR = 1.48f;
    T->TranslucentEmissive = 0.25f;
    T->bRemovable = true;
    return T;
}

FSceneNode* UWorld::AddSkeletalMeshNode(const FVector& WorldPos, uint64 ParentId)
{
    if (ParentId == 0) ParentId = RootEffectsFolderId;
    char Buf[64]{};
    std::snprintf(Buf, sizeof(Buf), "骨骼角色_%02u", UserEffectCounter++);
    FSceneNode* Sk = CreateNode(Buf, ESceneNodeType::SkeletalMesh, ParentId);
    if (!Sk) return nullptr;
    const FMatrix ParentInv = GetParentWorldMatrix(Sk->Id).Inverted();
    Sk->Transform.Position = ParentInv.TransformPosition(WorldPos);
    Sk->WorldMatrix = GetParentWorldMatrix(Sk->Id) * Sk->Transform.LocalMatrix();
    Sk->Transform.Rotation = FRotator(0.0f, -90.0f, 0.0f);
    Sk->SkelAnimClip = ESkeletalAnimClip::WalkCycle;
    Sk->bRemovable = true;
    return Sk;
}

FSceneNode* UWorld::AddVegetationNode(const FVector& WorldPos, uint64 ParentId)
{
    if (ParentId == 0) ParentId = RootEffectsFolderId;
    char Buf[64]{};
    std::snprintf(Buf, sizeof(Buf), "植被簇_%02u", UserEffectCounter++);
    FSceneNode* V = CreateNode(Buf, ESceneNodeType::Vegetation, ParentId);
    if (!V) return nullptr;
    const FMatrix ParentInv = GetParentWorldMatrix(V->Id).Inverted();
    V->Transform.Position = ParentInv.TransformPosition(WorldPos);
    V->WorldMatrix = GetParentWorldMatrix(V->Id) * V->Transform.LocalMatrix();
    V->bRemovable = true;
    return V;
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
    Copy->CloudCoverage = Src->CloudCoverage;
    Copy->CloudDensity = Src->CloudDensity;
    Copy->WindSpeed = Src->WindSpeed;
    Copy->AerialFogDensity = Src->AerialFogDensity;
    Copy->ParticleSpawnExtent = Src->ParticleSpawnExtent;
    Copy->ParticleColorA = Src->ParticleColorA;
    Copy->ParticleColorB = Src->ParticleColorB;
    Copy->ParticleCount = Src->ParticleCount;
    Copy->ParticleEmission = Src->ParticleEmission;
    Copy->ParticleSizeScale = Src->ParticleSizeScale;
    Copy->ParticleSimSpeed = Src->ParticleSimSpeed;
    Copy->ParticleSoftFadeCm = Src->ParticleSoftFadeCm;
    Copy->ParticleStyle = Src->ParticleStyle;
    Copy->BillboardColor = Src->BillboardColor;
    Copy->BillboardIntensity = Src->BillboardIntensity;
    Copy->BillboardSize = Src->BillboardSize;
    Copy->BillboardStyle = Src->BillboardStyle;
    Copy->BillboardSoftFadeCm = Src->BillboardSoftFadeCm;
    Copy->DecalHalfExtents = Src->DecalHalfExtents;
    Copy->DecalColor = Src->DecalColor;
    Copy->DecalOpacity = Src->DecalOpacity;
    Copy->DecalRoughness = Src->DecalRoughness;
    Copy->DecalMetallic = Src->DecalMetallic;
    Copy->DecalStyle = Src->DecalStyle;
    Copy->TranslucentColor = Src->TranslucentColor;
    Copy->TranslucentOpacity = Src->TranslucentOpacity;
    Copy->TranslucentRoughness = Src->TranslucentRoughness;
    Copy->TranslucentIOR = Src->TranslucentIOR;
    Copy->TranslucentEmissive = Src->TranslucentEmissive;
    Copy->TranslucentShape = Src->TranslucentShape;
    Copy->SkelColor = Src->SkelColor;
    Copy->SkelMetallic = Src->SkelMetallic;
    Copy->SkelRoughness = Src->SkelRoughness;
    Copy->SkelAnimSpeed = Src->SkelAnimSpeed;
    Copy->SkelAnimClip = Src->SkelAnimClip;
    Copy->SkelMesh = Src->SkelMesh;
    Copy->SkelClipIndex = Src->SkelClipIndex;
    Copy->SkelAnimMode = Src->SkelAnimMode;
    Copy->SkelStateMachine = Src->SkelStateMachine;
    Copy->SkelStateMachine.ResetRuntime();
    Copy->VegBaseColor = Src->VegBaseColor;
    Copy->VegTipColor = Src->VegTipColor;
    Copy->VegWindStrength = Src->VegWindStrength;
    Copy->VegWindSpeed = Src->VegWindSpeed;
    Copy->VegRoughness = Src->VegRoughness;
    Copy->PrimitiveIndex = -1; // Only duplicate transform/light/effect nodes without duplicating GPU mesh buffers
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
    if (Node->PrimitiveIndex >= 0 && Node->PrimitiveIndex < static_cast<int32>(Scene.Primitives.size()))
    {
        if (Scene.Primitives[Node->PrimitiveIndex])
        {
            Scene.Primitives[Node->PrimitiveIndex]->bVisible = false;
        }
    }
    AnimationSequence.RemoveTrack(NodeId);
    AnimationSequence.RemoveSkeletalTrack(NodeId);
    for (auto& Seq : AnimationSequences)
    {
        Seq.RemoveTrack(NodeId);
        Seq.RemoveSkeletalTrack(NodeId);
    }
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
    const float PreservedMoveSpeed = std::max(Camera.MoveSpeed, FCameraState::MinMoveSpeed);
    Camera = DefaultCamera;
    Camera.MoveSpeed = PreservedMoveSpeed;
    SyncCameraToNode();
    bHasPrevViewProj = false;
    bPendingTemporalReset = true;
    JitterIndex = 0;
}

void UWorld::ApplyCameraPreset(int32 PresetIndex)
{
    const float PreservedMoveSpeed = std::max(Camera.MoveSpeed, FCameraState::MinMoveSpeed);
    if (bIsLargeInterior)
    {
        switch (PresetIndex)
        {
        case 0: // Atrium GI overview
            Camera.Position = FVector(80.0f, -794.3f, 133.9f);
            Camera.YawDeg = 90.0f;
            Camera.PitchDeg = 4.0f;
            Camera.FovDeg = 52.0f;
            break;
        case 1: // Looking up at atrium sky & volumetric clouds
            Camera.Position = FVector(30.0f, -350.0f, 120.0f);
            Camera.YawDeg = 90.0f;
            Camera.PitchDeg = 38.0f;
            Camera.FovDeg = 55.0f;
            break;
        case 2: // Colonnade shadows & stone floor close-up
            Camera.Position = FVector(140.0f, 260.0f, 145.0f);
            Camera.YawDeg = -112.0f;
            Camera.PitchDeg = -12.0f;
            Camera.FovDeg = 52.0f;
            break;
        case 3: // Dynamic effects / skeletal / crystal / vegetation
        default:
            Camera.Position = FVector(-120.0f, -610.0f, 95.0f);
            Camera.YawDeg = 62.0f;
            Camera.PitchDeg = -5.0f;
            Camera.FovDeg = 50.0f;
            break;
        }
    }
    else
    {
        static constexpr float AzimuthDeg[4]   = { -150.0f, -60.0f, 30.0f, 120.0f };
        static constexpr float ElevationDeg[4] = { 22.0f, 34.0f, 18.0f, 28.0f };
        static constexpr float DistScale[4]    = { 1.35f, 1.55f, 1.15f, 1.40f };
        const int32 Idx = std::clamp(PresetIndex, 0, 3);
        const float Az = DegreesToRadians(AzimuthDeg[Idx]);
        const float El = DegreesToRadians(ElevationDeg[Idx]);
        const float Dist = std::max(120.0f, SceneRadius * DistScale[Idx]);
        Camera.Position = SceneCenter + FVector(
            std::cos(El) * std::cos(Az) * Dist,
            std::cos(El) * std::sin(Az) * Dist,
            std::sin(El) * Dist);
        const FVector ToCenter = (SceneCenter - Camera.Position).GetSafeNormal();
        Camera.YawDeg = RadiansToDegrees(std::atan2(ToCenter.Y, ToCenter.X));
        Camera.PitchDeg = RadiansToDegrees(std::asin(std::clamp(ToCenter.Z, -0.99f, 0.99f)));
        Camera.FovDeg = 52.0f;
    }
    Camera.MoveSpeed = PreservedMoveSpeed;
    SyncCameraToNode();
    bHasPrevViewProj = false;
    bPendingTemporalReset = true;
    JitterIndex = 0;
}

void UWorld::UpdateNodeWorldRecursive(uint64 NodeId, const FMatrix& ParentWorld, float TimeSec, bool bAdvancePrevTransforms)
{
    (void)TimeSec;
    FSceneNode* Node = FindNode(NodeId);
    if (!Node) return;

    if (bAdvancePrevTransforms && Node->bHasPrevWorldMatrix)
    {
        Node->PrevWorldMatrix = Node->WorldMatrix;
    }

    Node->WorldMatrix = ParentWorld * Node->Transform.LocalMatrix();

    if (!Node->bHasPrevWorldMatrix)
    {
        Node->PrevWorldMatrix = Node->WorldMatrix;
        Node->bHasPrevWorldMatrix = true;
    }

    for (uint64 ChildId : Node->ChildIds)
    {
        UpdateNodeWorldRecursive(ChildId, Node->WorldMatrix, TimeSec, bAdvancePrevTransforms);
    }
}

void UWorld::UpdateSceneGraphAndSyncScene(float TimeSec, bool bAdvancePrevTransforms)
{
    for (FSceneNode* Root : GetRootNodes())
    {
        UpdateNodeWorldRecursive(Root->Id, FMatrix::Identity(), TimeSec, bAdvancePrevTransforms);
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
    Scene.SkyAtmosphere = FSkyAtmosphereData{};
    Scene.ParticleEmitters.clear();
    Scene.Billboards.clear();
    Scene.Decals.clear();
    Scene.TranslucentObjects.clear();
    Scene.SkeletalMeshes.clear();
    Scene.VegetationClusters.clear();
    bool bSetSky = false;
    FBox WorldSceneBounds;
    WorldSceneBounds.bIsValid = false;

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
                Proxy->PrevLocalToWorld = N->PrevWorldMatrix;
                Proxy->LocalToWorld = N->WorldMatrix;
                Proxy->bVisible = bActive;
                Proxy->bCastShadow = N->bCastShadow;
                Proxy->bIsFoliage = N->bIsFoliage;
                Proxy->FoliageWindStrength = N->FoliageWindStrength;
                Proxy->FoliageWindSpeed = N->FoliageWindSpeed;
                if (bActive && Proxy->Mesh && Proxy->Mesh->RenderData.LocalBounds.bIsValid)
                {
                    const FBox& LB = Proxy->Mesh->RenderData.LocalBounds;
                    const FVector Corners[8] = {
                        { LB.Min.X, LB.Min.Y, LB.Min.Z }, { LB.Max.X, LB.Min.Y, LB.Min.Z },
                        { LB.Min.X, LB.Max.Y, LB.Min.Z }, { LB.Max.X, LB.Max.Y, LB.Min.Z },
                        { LB.Min.X, LB.Min.Y, LB.Max.Z }, { LB.Max.X, LB.Min.Y, LB.Max.Z },
                        { LB.Min.X, LB.Max.Y, LB.Max.Z }, { LB.Max.X, LB.Max.Y, LB.Max.Z }
                    };
                    for (int ci = 0; ci < 8; ++ci)
                    {
                        const FVector WP = Proxy->LocalToWorld.TransformPosition(Corners[ci]);
                        if (!WorldSceneBounds.bIsValid)
                        {
                            WorldSceneBounds.Min = WP;
                            WorldSceneBounds.Max = WP;
                            WorldSceneBounds.bIsValid = true;
                        }
                        else
                        {
                            WorldSceneBounds.Min.X = std::min(WorldSceneBounds.Min.X, WP.X);
                            WorldSceneBounds.Min.Y = std::min(WorldSceneBounds.Min.Y, WP.Y);
                            WorldSceneBounds.Min.Z = std::min(WorldSceneBounds.Min.Z, WP.Z);
                            WorldSceneBounds.Max.X = std::max(WorldSceneBounds.Max.X, WP.X);
                            WorldSceneBounds.Max.Y = std::max(WorldSceneBounds.Max.Y, WP.Y);
                            WorldSceneBounds.Max.Z = std::max(WorldSceneBounds.Max.Z, WP.Z);
                        }
                    }
                }
            }
        }
        else if (N->Type == ESceneNodeType::SkyAtmosphere && bActive && !bSetSky)
        {
            bSetSky = true;
            Scene.SkyAtmosphere.bEnabled = true;
            Scene.SkyAtmosphere.CloudCoverage = N->CloudCoverage;
            Scene.SkyAtmosphere.CloudDensity = N->CloudDensity;
            Scene.SkyAtmosphere.WindSpeed = N->WindSpeed;
            Scene.SkyAtmosphere.AerialFogDensity = N->AerialFogDensity;
        }
        else if (N->Type == ESceneNodeType::ParticleEmitter && bActive)
        {
            FParticleEmitterData Em;
            Em.WorldPosition = TransformPositionFromMatrix(N->WorldMatrix);
            Em.SpawnExtent = FVector(
                std::max(10.0f, N->ParticleSpawnExtent.X * std::abs(N->Transform.Scale.X)),
                std::max(10.0f, N->ParticleSpawnExtent.Y * std::abs(N->Transform.Scale.Y)),
                std::max(10.0f, N->ParticleSpawnExtent.Z * std::abs(N->Transform.Scale.Z)));
            Em.ColorA = N->ParticleColorA;
            Em.ColorB = N->ParticleColorB;
            Em.ActiveParticleCount = N->ParticleCount;
            Em.EmissionScale = N->ParticleEmission;
            Em.ParticleSizeScale = N->ParticleSizeScale;
            Em.SimulationSpeed = N->ParticleSimSpeed;
            Em.SoftFadeCm = N->ParticleSoftFadeCm;
            Em.Style = N->ParticleStyle;
            Scene.ParticleEmitters.push_back(Em);
        }
        else if (N->Type == ESceneNodeType::Billboard && bActive)
        {
            FBillboardData BB;
            BB.WorldPosition = TransformPositionFromMatrix(N->WorldMatrix);
            BB.Size = FVector2D(
                std::max(2.0f, N->BillboardSize.X * std::abs(N->Transform.Scale.X)),
                std::max(2.0f, N->BillboardSize.Y * std::abs(N->Transform.Scale.Z)));
            BB.Color = N->BillboardColor;
            BB.Intensity = N->BillboardIntensity;
            BB.Style = N->BillboardStyle;
            BB.SoftFadeCm = N->BillboardSoftFadeCm;
            Scene.Billboards.push_back(BB);
        }
        else if (N->Type == ESceneNodeType::Decal && bActive)
        {
            FDecalData D;
            const FMatrix BoxWorld = N->WorldMatrix * FMatrix::Scale(FVector(
                std::max(5.0f, N->DecalHalfExtents.X),
                std::max(5.0f, N->DecalHalfExtents.Y),
                std::max(5.0f, N->DecalHalfExtents.Z)));
            D.InvDecalMatrix = BoxWorld.Inverted();
            const FVector UpVec = N->WorldMatrix.TransformVector(FVector::UpVector()).GetSafeNormal();
            D.DecalUp = (UpVec.SizeSquared() > 1e-4f) ? UpVec : FVector::UpVector();
            D.Color = N->DecalColor;
            D.Opacity = std::clamp(N->DecalOpacity, 0.0f, 1.0f);
            D.Roughness = std::clamp(N->DecalRoughness, 0.04f, 1.0f);
            D.Metallic = std::clamp(N->DecalMetallic, 0.0f, 1.0f);
            D.Style = N->DecalStyle;
            D.BlendMode = N->DecalBlendMode;
            D.SortOrder = N->DecalSortOrder;
            D.AlbedoTexturePath = N->DecalAlbedoTexturePath;
            D.NormalTexturePath = N->DecalNormalTexturePath;
            D.ORMTexturePath = N->DecalORMTexturePath;
            Scene.Decals.push_back(D);
        }
        else if (N->Type == ESceneNodeType::TranslucentMesh && bActive)
        {
            FTranslucentObjectData T;
            T.LocalToWorld = N->WorldMatrix;
            T.WorldPosition = TransformPositionFromMatrix(N->WorldMatrix);
            T.BaseColor = N->TranslucentColor;
            T.Opacity = std::clamp(N->TranslucentOpacity, 0.02f, 0.98f);
            T.Roughness = std::clamp(N->TranslucentRoughness, 0.04f, 1.0f);
            T.IOR = std::clamp(N->TranslucentIOR, 1.0f, 2.5f);
            T.EmissiveIntensity = std::max(0.0f, N->TranslucentEmissive);
            T.Shape = N->TranslucentShape;
            Scene.TranslucentObjects.push_back(T);
        }
        else if (N->Type == ESceneNodeType::SkeletalMesh && bActive)
        {
            FSkeletalMeshData Sk;
            Sk.InstanceId = N->Id;
            Sk.LocalToWorld = N->WorldMatrix;
            Sk.PrevLocalToWorld = N->PrevWorldMatrix;
            Sk.BaseColor = N->SkelColor;
            Sk.Metallic = std::clamp(N->SkelMetallic, 0.0f, 1.0f);
            Sk.Roughness = std::clamp(N->SkelRoughness, 0.05f, 1.0f);
            Sk.AnimSpeed = std::clamp(N->SkelAnimSpeed, 0.0f, 5.0f);
            Sk.AnimClip = N->SkelAnimClip;
            Sk.Mesh = N->SkelMesh;
            Sk.ClipIndex = N->SkelClipIndex;
            Sk.PoseEval = N->SkelPoseEval;
            Scene.SkeletalMeshes.push_back(Sk);
        }
        else if (N->Type == ESceneNodeType::Vegetation && bActive)
        {
            FVegetationClusterData V;
            V.LocalToWorld = N->WorldMatrix;
            V.PrevLocalToWorld = N->PrevWorldMatrix;
            V.BaseColor = N->VegBaseColor;
            V.TipColor = N->VegTipColor;
            V.WindStrength = std::clamp(N->VegWindStrength, 0.0f, 60.0f);
            V.WindSpeed = std::clamp(N->VegWindSpeed, 0.0f, 6.0f);
            V.Roughness = std::clamp(N->VegRoughness, 0.05f, 1.0f);
            Scene.VegetationClusters.push_back(V);
        }
    }

    if (WorldSceneBounds.bIsValid)
    {
        Scene.SceneBounds = WorldSceneBounds;
        SceneBounds = WorldSceneBounds;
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
    for (const auto& N : Nodes)
    {
        if (!N || N->Type != ESceneNodeType::SkeletalMesh) continue;
        if (N->SkelAnimMode == ESkeletalAnimMode::StateMachine)
        {
            if (N->SkelStateMachine.States.empty() && N->SkelMesh && N->SkelMesh->HasSkeleton())
            {
                N->SkelStateMachine = FAnimStateMachine::CreateDefaultForSkeleton(N->SkelMesh->RenderData.Skeleton);
            }
            N->SkelStateMachine.Tick(DeltaSec, N->SkelPoseEval);
        }
        else if (N->SkelAnimMode == ESkeletalAnimMode::Sequencer)
        {
            const FSkeletalAnimTrack* SkTr = AnimationSequence.FindSkeletalTrack(N->Id);
            if (SkTr && SkTr->bEnabled && !SkTr->Sections.empty())
            {
                if (!AnimationSequence.bPlaying)
                {
                    SkTr->Evaluate(AnimationSequence.CurrentTime, N->SkelPoseEval);
                }
            }
            else
            {
                N->SkelPoseEval.bUseExplicitPose = false;
            }
        }
        else
        {
            N->SkelPoseEval.bUseExplicitPose = false;
        }
    }
    UpdateSceneGraphAndSyncScene(TimeSec);
}

namespace
{
    float HaltonSequence(uint32 Index, uint32 Base)
    {
        float F = 1.0f;
        float R = 0.0f;
        while (Index > 0u)
        {
            F /= static_cast<float>(Base);
            R += F * static_cast<float>(Index % Base);
            Index /= Base;
        }
        return R;
    }
}

FSceneView UWorld::BuildSceneView(const FIntPoint& ViewportSize, float TimeSec, bool bEnableJitter)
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

    const FMatrix UnjitteredProj = FMatrix::PerspectiveReversedZ(DegreesToRadians(Camera.FovDeg), Aspect, View.NearZ);
    View.ViewProjMatrixUnjittered = UnjitteredProj * View.ViewMatrix;
    View.InvViewProjMatrixUnjittered = View.ViewProjMatrixUnjittered.Inverted();

    FMatrix JitteredProj = UnjitteredProj;
    if (bEnableJitter)
    {
        const uint32 SampleIdx = (JitterIndex % 16u) + 1u;
        const float Hx = HaltonSequence(SampleIdx, 2u) - 0.5f;
        const float Hy = HaltonSequence(SampleIdx, 3u) - 0.5f;
        View.JitterOffset = FVector2D((2.0f * Hx) / W, (2.0f * Hy) / H);
        // Column-major glm::mat4: M[2][0]/M[2][1] multiply z_view (= w_clip) to shift NDC X/Y
        JitteredProj.M[2][0] += View.JitterOffset.X;
        JitteredProj.M[2][1] += View.JitterOffset.Y;
        View.JitterFrameIndex = JitterIndex++;
    }
    else
    {
        View.JitterOffset = FVector2D(0.0f, 0.0f);
        View.JitterFrameIndex = 0u;
    }

    View.ProjMatrix = JitteredProj;
    View.ViewProjMatrix = JitteredProj * View.ViewMatrix;
    View.InvViewProjMatrix = View.ViewProjMatrix.Inverted();
    View.PrevViewProjMatrix = bHasPrevViewProj ? PrevViewProj : View.ViewProjMatrix;
    View.PrevViewProjMatrixUnjittered = bHasPrevViewProj ? PrevViewProjUnjittered : View.ViewProjMatrixUnjittered;
    View.PrevJitterOffset = bHasPrevViewProj ? PrevJitterOffset : View.JitterOffset;
    View.bResetTemporalHistory = bPendingTemporalReset || !bHasPrevViewProj;
    bPendingTemporalReset = false;
    View.TimeSeconds = TimeSec;
    View.PrevTimeSeconds = bHasPrevViewProj ? PrevTimeSeconds : TimeSec;

    PrevViewProj = View.ViewProjMatrix;
    PrevViewProjUnjittered = View.ViewProjMatrixUnjittered;
    PrevJitterOffset = View.JitterOffset;
    PrevTimeSeconds = TimeSec;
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
    Copy->LoadedModelPath = LoadedModelPath;
    Copy->BgmRelativePath = BgmRelativePath;
    Copy->DefaultBgmRelativePath = DefaultBgmRelativePath;
    Copy->SceneFilePath = SceneFilePath;
    Copy->SceneDirectory = SceneDirectory;
    Copy->PrimaryMesh = PrimaryMesh;
    Copy->AuxiliaryMeshes = AuxiliaryMeshes;
    Copy->BaseLightIntensities = BaseLightIntensities;
    Copy->NextNodeId = NextNodeId;
    Copy->RootLightsFolderId = RootLightsFolderId;
    Copy->RootMeshesFolderId = RootMeshesFolderId;
    Copy->RootEffectsFolderId = RootEffectsFolderId;
    Copy->CameraNodeId = CameraNodeId;
    Copy->EnvironmentNodeId = EnvironmentNodeId;
    Copy->SkyAtmosphereNodeId = SkyAtmosphereNodeId;
    Copy->PrimarySunNodeId = PrimarySunNodeId;
    Copy->UserLightCounter = UserLightCounter;
    Copy->UserEffectCounter = UserEffectCounter;
    Copy->AnimationSequence = AnimationSequence;
    Copy->AnimationSequence.CurrentTime = 0.0f;
    Copy->AnimationSequence.bPlaying = Copy->AnimationSequence.HasAnyTracks();
    Copy->AnimationSequences = AnimationSequences;
    Copy->ActiveSequenceIndex = ActiveSequenceIndex;
    Copy->EnsureAnimationSequenceList();
    Copy->AnimationSequences[static_cast<size_t>(Copy->ActiveSequenceIndex)] = Copy->AnimationSequence;
    Copy->Nodes.reserve(Nodes.size());
    for (const auto& N : Nodes)
    {
        if (!N) continue;
        auto NC = std::make_shared<FSceneNode>(*N);
        NC->SkelStateMachine.ResetRuntime();
        Copy->Nodes.push_back(std::move(NC));
    }
    Copy->Scene.DirectionalLight = Scene.DirectionalLight;
    Copy->Scene.PointLights = Scene.PointLights;
    Copy->Scene.SkyAtmosphere = Scene.SkyAtmosphere;
    Copy->Scene.ParticleEmitters = Scene.ParticleEmitters;
    Copy->Scene.Ribbons = Scene.Ribbons;
    Copy->Scene.Billboards = Scene.Billboards;
    Copy->Scene.Decals = Scene.Decals;
    Copy->Scene.TranslucentObjects = Scene.TranslucentObjects;
    Copy->Scene.SkeletalMeshes = Scene.SkeletalMeshes;
    Copy->Scene.VegetationClusters = Scene.VegetationClusters;
    Copy->Scene.Primitives.reserve(Scene.Primitives.size());
    for (const auto& P : Scene.Primitives)
    {
        if (!P) continue;
        Copy->Scene.Primitives.push_back(std::make_shared<FPrimitiveSceneProxy>(*P));
    }
    return Copy;
}

void UWorld::EnsureAnimationSequenceList()
{
    if (AnimationSequences.empty())
    {
        AnimationSequences.push_back(AnimationSequence);
        ActiveSequenceIndex = 0;
        return;
    }
    ActiveSequenceIndex = std::clamp(ActiveSequenceIndex, 0, static_cast<int32>(AnimationSequences.size()) - 1);
}

void UWorld::SyncActiveSequenceToList()
{
    EnsureAnimationSequenceList();
    AnimationSequences[static_cast<size_t>(ActiveSequenceIndex)] = AnimationSequence;
}

bool UWorld::SetActiveAnimationSequence(int32 Index, bool bResetTime)
{
    SyncActiveSequenceToList();
    if (Index < 0 || Index >= static_cast<int32>(AnimationSequences.size()))
    {
        return false;
    }
    const bool bWasPlaying = AnimationSequence.bPlaying;
    ActiveSequenceIndex = Index;
    AnimationSequence = AnimationSequences[static_cast<size_t>(Index)];
    if (bResetTime)
    {
        AnimationSequence.CurrentTime = 0.0f;
    }
    AnimationSequence.bPlaying = bWasPlaying || AnimationSequence.bPlaying;
    BgmRelativePath = !AnimationSequence.BgmRelativePath.empty()
        ? AnimationSequence.BgmRelativePath
        : DefaultBgmRelativePath;

    for (const auto& SkTr : AnimationSequence.SkeletalTracks)
    {
        if (FSceneNode* N = FindNode(SkTr.TargetNodeId))
        {
            if (N->Type == ESceneNodeType::SkeletalMesh)
            {
                N->SkelAnimMode = ESkeletalAnimMode::Sequencer;
                if (!SkTr.Sections.empty())
                {
                    N->SkelClipIndex = SkTr.Sections[0].ClipIndex;
                }
            }
        }
    }

    AnimationSequence.EvaluateAndApply(*this, AnimationSequence.CurrentTime);
    UpdateSceneGraphAndSyncScene(AnimationSequence.CurrentTime, /*bAdvancePrevTransforms=*/false);
    return true;
}

int32 UWorld::AddAnimationSequence(const FAnimationSequence& Seq, bool bActivate)
{
    SyncActiveSequenceToList();
    const int32 NewIdx = static_cast<int32>(AnimationSequences.size());
    AnimationSequences.push_back(Seq);
    if (bActivate)
    {
        SetActiveAnimationSequence(NewIdx, /*bResetTime=*/true);
    }
    return NewIdx;
}

bool UWorld::RemoveAnimationSequence(int32 Index)
{
    SyncActiveSequenceToList();
    if (AnimationSequences.size() <= 1 || Index < 0 || Index >= static_cast<int32>(AnimationSequences.size()))
    {
        return false;
    }
    AnimationSequences.erase(AnimationSequences.begin() + Index);
    if (ActiveSequenceIndex >= static_cast<int32>(AnimationSequences.size()))
    {
        ActiveSequenceIndex = static_cast<int32>(AnimationSequences.size()) - 1;
    }
    else if (Index < ActiveSequenceIndex)
    {
        --ActiveSequenceIndex;
    }
    AnimationSequence = AnimationSequences[static_cast<size_t>(ActiveSequenceIndex)];
    BgmRelativePath = !AnimationSequence.BgmRelativePath.empty()
        ? AnimationSequence.BgmRelativePath
        : DefaultBgmRelativePath;
    AnimationSequence.EvaluateAndApply(*this, AnimationSequence.CurrentTime);
    UpdateSceneGraphAndSyncScene(AnimationSequence.CurrentTime, /*bAdvancePrevTransforms=*/false);
    return true;
}

void UWorld::ClearGPUResources()
{
    Scene.Primitives.clear();
    Nodes.clear();
    AuxiliaryMeshes.clear();
    PrimaryMesh.reset();
    BgmRelativePath.clear();
    DefaultBgmRelativePath.clear();
}
