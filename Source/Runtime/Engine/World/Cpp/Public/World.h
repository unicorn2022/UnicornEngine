#pragma once

#include "Scene.h"
#include "PhysicsScene.h"
#include "AnimationSequence.h"
#include "AnimStateMachine.h"
#include <algorithm>
#include <cmath>

struct FCameraState
{
    static constexpr float MinMoveSpeed = 50.0f;

    FVector Position = FVector(-400.0f, 0.0f, 185.0f);
    float YawDeg = 0.0f;
    float PitchDeg = 6.0f;
    float FovDeg = 52.0f;
    float NearZ = 10.0f;
    float FarZ = 12000.0f;
    float MoveSpeed = 380.0f;

    void AdjustMoveSpeedByWheel(float WheelDelta)
    {
        if (std::abs(WheelDelta) < 1e-4f) return;
        const float Factor = std::pow(1.20f, WheelDelta);
        const float NextSpeed = std::round(MoveSpeed * Factor);
        if (std::isfinite(NextSpeed))
        {
            MoveSpeed = std::max(NextSpeed, MinMoveSpeed);
        }
    }
};

enum class ESceneNodeType : uint8
{
    Folder = 0,
    Camera,
    DirectionalLight,
    PointLight,
    StaticMesh,
    PostProcessAndGI,
    SkyAtmosphere,
    ParticleEmitter,
    Billboard,
    Decal,
    TranslucentMesh,
    SkeletalMesh,
    Vegetation
};

struct FSceneNode
{
    uint64 Id = 0;
    FString Name;
    ESceneNodeType Type = ESceneNodeType::Folder;
    uint64 ParentId = 0; // 0 = root
    TArray<uint64> ChildIds;
    bool bEnabled = true;
    bool bRemovable = true;

    FTransformComponent Transform;
    FMatrix WorldMatrix = FMatrix::Identity();
    FMatrix PrevWorldMatrix = FMatrix::Identity();
    bool bHasPrevWorldMatrix = false;

    // Light payload (DirectionalLight / PointLight)
    FVector LightColor = FVector(1.0f, 0.96f, 0.88f);
    float LightIntensity = 5.2f;
    float LightRadius = 450.0f;
    bool bCastShadow = false;

    // StaticMesh payload
    int32 PrimitiveIndex = -1;
    bool bIsFoliage = false;
    float FoliageWindStrength = 14.0f;
    float FoliageWindSpeed = 1.8f;

    // SkyAtmosphere payload
    float CloudCoverage = 0.48f;
    float CloudDensity = 0.85f;
    float WindSpeed = 1.0f;
    float AerialFogDensity = 0.000045f;

    // ParticleEmitter payload
    FVector ParticleSpawnExtent = FVector(500.0f, 700.0f, 340.0f);
    FVector ParticleColorA = FVector(1.0f, 0.55f, 0.16f);
    FVector ParticleColorB = FVector(0.82f, 0.90f, 1.0f);
    uint32 ParticleCount = 1024;
    float ParticleEmission = 1.8f;
    float ParticleSizeScale = 1.0f;
    float ParticleSimSpeed = 1.0f;
    float ParticleSoftFadeCm = 35.0f;
    EParticleEmitterStyle ParticleStyle = EParticleEmitterStyle::AmbientEmbers;

    // Billboard payload
    FVector BillboardColor = FVector(0.35f, 0.85f, 1.0f);
    float BillboardIntensity = 2.4f;
    FVector2D BillboardSize = FVector2D(64.0f, 64.0f);
    EBillboardStyle BillboardStyle = EBillboardStyle::RingBeacon;
    float BillboardSoftFadeCm = 25.0f;

    // Decal payload
    FVector DecalHalfExtents = FVector(120.0f, 120.0f, 60.0f);
    FVector DecalColor = FVector(0.95f, 0.72f, 0.25f);
    float DecalOpacity = 0.85f;
    float DecalRoughness = 0.25f;
    float DecalMetallic = 0.1f;
    EDecalStyle DecalStyle = EDecalStyle::EmblemRing;
    EDecalBlendMode DecalBlendMode = EDecalBlendMode::Translucent;
    int32 DecalSortOrder = 0;
    FString DecalAlbedoTexturePath;
    FString DecalNormalTexturePath;
    FString DecalORMTexturePath;

    // TranslucentMesh payload
    FVector TranslucentColor = FVector(0.35f, 0.85f, 1.0f);
    float TranslucentOpacity = 0.42f;
    float TranslucentRoughness = 0.08f;
    float TranslucentIOR = 1.45f;
    float TranslucentEmissive = 0.35f;
    ETranslucentShape TranslucentShape = ETranslucentShape::CrystalSphere;

    // SkeletalMesh payload
    FVector SkelColor = FVector(0.76f, 0.78f, 0.84f);
    float SkelMetallic = 0.65f;
    float SkelRoughness = 0.32f;
    float SkelAnimSpeed = 1.0f;
    ESkeletalAnimClip SkelAnimClip = ESkeletalAnimClip::WaveGreeting;
    TSharedPtr<UStaticMesh> SkelMesh;
    FString SkelModelRelativePath;
    uint32 SkelClipIndex = 0;
    ESkeletalAnimMode SkelAnimMode = ESkeletalAnimMode::SingleClip;
    FSkeletalPoseEval SkelPoseEval;
    FAnimStateMachine SkelStateMachine;

    // Vegetation payload
    FVector VegBaseColor = FVector(0.14f, 0.36f, 0.12f);
    FVector VegTipColor = FVector(0.38f, 0.68f, 0.20f);
    float VegWindStrength = 14.0f;
    float VegWindSpeed = 1.8f;
    float VegRoughness = 0.52f;
};

class UWorld
{
public:
    UWorld();

    bool PrepareStaticMeshSceneCPU(
        const FString& ModelPath,
        uint32 InstanceCount,
        uint32 LightCount,
        const FString& CacheDirOverride = "",
        struct FSceneImportProgress* Progress = nullptr);

    bool PrepareSceneFromFileCPU(
        const FString& FilePath,
        struct FSceneImportProgress* Progress = nullptr);

    void BeginCommitToGPU(class FDynamicRHI& RHI, struct FSceneImportProgress* Progress = nullptr);
    bool StepCommitToGPU(class FDynamicRHI& RHI, double BudgetMs, struct FSceneImportProgress* Progress = nullptr);
    void CommitToGPU(class FDynamicRHI& RHI, struct FSceneImportProgress* Progress = nullptr);

    bool LoadStaticMeshScene(
        const FString& ModelPath,
        uint32 InstanceCount,
        uint32 LightCount,
        class FDynamicRHI& RHI,
        const FString& CacheDirOverride = "");

    bool SaveSceneToFile(const FString& FilePath, bool bUpdateActivePaths = true, const FString& ExportCacheDir = "");
    bool LoadSceneFromFile(const FString& FilePath, class FDynamicRHI& RHI);

    void Tick(float DeltaSec, float TimeSec);
    void ResetCameraToDefault();
    void ApplyCameraPreset(int32 PresetIndex);
    void SyncCameraToNode();
    FSceneView BuildSceneView(const FIntPoint& ViewportSize, float TimeSec, bool bEnableJitter = false);

    // Scene Graph node API
    FSceneNode* FindNode(uint64 NodeId);
    const FSceneNode* FindNode(uint64 NodeId) const;
    TArray<FSceneNode*> GetRootNodes() const;
    FSceneNode* CreateNode(const FString& Name, ESceneNodeType Type, uint64 ParentId = 0);
    FSceneNode* AddPointLightNode(const FVector& WorldPos, uint64 ParentId = 0, bool bCastShadow = true);
    FSceneNode* AddDirectionalLightNode(uint64 ParentId = 0);
    FSceneNode* AddSkyAtmosphereNode(uint64 ParentId = 0);
    FSceneNode* AddParticleEmitterNode(const FVector& WorldPos, uint64 ParentId = 0);
    FSceneNode* AddBillboardNode(const FVector& WorldPos, uint64 ParentId = 0, EBillboardStyle Style = EBillboardStyle::RingBeacon);
    FSceneNode* AddDecalNode(const FVector& WorldPos, uint64 ParentId = 0, EDecalStyle Style = EDecalStyle::EmblemRing);
    FSceneNode* AddTranslucentNode(const FVector& WorldPos, uint64 ParentId = 0, ETranslucentShape Shape = ETranslucentShape::CrystalSphere);
    FSceneNode* AddSkeletalMeshNode(const FVector& WorldPos, uint64 ParentId = 0);
    FSceneNode* AddVegetationNode(const FVector& WorldPos, uint64 ParentId = 0);
    FSceneNode* DuplicateNode(uint64 NodeId);
    bool DeleteNode(uint64 NodeId);
    bool ReparentNode(uint64 NodeId, uint64 NewParentId);
    bool IsDescendantOf(uint64 CandidateId, uint64 AncestorId) const;
    FMatrix GetParentWorldMatrix(uint64 NodeId) const;
    void UpdateSceneGraphAndSyncScene(float TimeSec, bool bAdvancePrevTransforms = true);

    // Deep-copy scene state (nodes/proxies/lights/camera) for zero-pollution Play-In-Editor
    TSharedPtr<UWorld> CloneForPIE() const;
    void ClearGPUResources();

    FScene Scene;
    TUniquePtr<IPhysicsScene> PhysicsScene;
    FCameraState Camera;
    FCameraState DefaultCamera;
    FBox SceneBounds;
    FVector SceneCenter = FVector::ZeroVector();
    float SceneExtentX = 100.0f;
    float SceneExtentY = 100.0f;
    float SceneRadius = 150.0f;
    uint32 GridSide = 1;
    uint32 RequestedInstances = 1;
    uint32 RequestedLights = 16;
    float PointLightIntensityScale = 1.0f;
    bool bEnablePointLights = true;
    bool bIsLargeInterior = false;
    FString LoadedModelPath;
    FString BgmRelativePath;
    FString DefaultBgmRelativePath;
    FString SceneFilePath;
    FString SceneDirectory;
    TSharedPtr<UStaticMesh> PrimaryMesh;
    TArray<TSharedPtr<UStaticMesh>> AuxiliaryMeshes;

    // Scene Graph storage & well-known root IDs
    TArray<TSharedPtr<FSceneNode>> Nodes;
    uint64 NextNodeId = 1;
    uint64 RootLightsFolderId = 0;
    uint64 RootMeshesFolderId = 0;
    uint64 RootEffectsFolderId = 0;
    uint64 CameraNodeId = 0;
    uint64 EnvironmentNodeId = 0;
    uint64 SkyAtmosphereNodeId = 0;
    uint64 PrimarySunNodeId = 0;

    // Transform Animation Sequence (active live timeline + multi-sequence library)
    FAnimationSequence AnimationSequence;
    TArray<FAnimationSequence> AnimationSequences;
    int32 ActiveSequenceIndex = 0;

    void EnsureAnimationSequenceList();
    void SyncActiveSequenceToList();
    bool SetActiveAnimationSequence(int32 Index, bool bResetTime = true);
    int32 AddAnimationSequence(const FAnimationSequence& Seq, bool bActivate = false);
    bool RemoveAnimationSequence(int32 Index);

private:
    void BuildDefaultSceneGraph();
    void BakeDefaultLightTrack(FSceneNode& Node, uint32 Index, uint32 Total);
    void UpdateNodeWorldRecursive(uint64 NodeId, const FMatrix& ParentWorld, float TimeSec, bool bAdvancePrevTransforms);
    void DetachFromParent(FSceneNode& Node);
    void DeleteSubtreeRecursive(uint64 NodeId);

    FMatrix PrevViewProj = FMatrix::Identity();
    FMatrix PrevViewProjUnjittered = FMatrix::Identity();
    FVector2D PrevJitterOffset{ 0.0f, 0.0f };
    float PrevTimeSeconds = 0.0f;
    uint32 JitterIndex = 0;
    bool bHasPrevViewProj = false;
    bool bPendingTemporalReset = true;
    uint32 UserLightCounter = 1;
    uint32 UserEffectCounter = 1;
    TArray<float> BaseLightIntensities;
};
