#pragma once

#include "CoreMinimal.h"
#include "Math/UnicornMath.h"
#include "StaticMesh.h"
#include "RDGBuilder.h"

#include <unordered_set>

struct FSceneGeometryStats
{
    uint64 TotalTriangles     = 0;
    uint64 VisibleTriangles   = 0;
    uint64 TotalVertices      = 0;
    uint64 UniqueMeshVertices = 0;
    uint32 TotalInstances     = 0;
    uint32 VisibleInstances   = 0;
    uint64 TotalMeshlets      = 0;
};

struct FPrimitiveSceneProxy
{
    FString Name;
    TSharedPtr<UStaticMesh> Mesh;
    FMatrix LocalToWorld = FMatrix::Identity();
    FMatrix PrevLocalToWorld = FMatrix::Identity();
    bool bCastShadow = true;
    bool bVisible = true;
    bool bIsFoliage = false;
    float FoliageWindStrength = 14.0f;
    float FoliageWindSpeed = 1.8f;
};

struct FDirectionalLightData
{
    FVector Direction = FVector(0.45f, 0.35f, -0.82f).GetSafeNormal(); // Points along light rays
    FVector Color = FVector(1.0f, 0.96f, 0.88f);
    float Intensity = 3.2f;
    bool bEnabled = true;
    bool bCastShadow = true;
};

struct FPointLightData
{
    FVector Position = FVector::ZeroVector();
    float Radius = 500.0f; // cm
    FVector Color = FVector(1.0f, 1.0f, 1.0f);
    float Intensity = 2.5f;
    bool bCastShadow = false;
    int32 ShadowSlot = -1;
};

struct FSkyAtmosphereData
{
    bool bEnabled = false;
    float CloudCoverage = 0.48f;
    float CloudDensity = 0.85f;
    float WindSpeed = 1.0f;
    float AerialFogDensity = 0.000045f;
};

struct FParticleEmitterData
{
    FVector WorldPosition = FVector::ZeroVector();
    FVector SpawnExtent = FVector(500.0f, 700.0f, 340.0f);
    FVector ColorA = FVector(1.0f, 0.55f, 0.16f);
    FVector ColorB = FVector(0.82f, 0.90f, 1.0f);
    uint32 ActiveParticleCount = 1024;
    float EmissionScale = 1.8f;
    float ParticleSizeScale = 1.0f;
    float SimulationSpeed = 1.0f;
    float SoftFadeCm = 35.0f;
};

enum class EBillboardStyle : uint32
{
    SoftGlow   = 0,
    RingBeacon = 1,
    StarFlare  = 2
};

struct FBillboardData
{
    FVector WorldPosition = FVector::ZeroVector();
    FVector2D Size = FVector2D(64.0f, 64.0f);
    FVector Color = FVector(0.35f, 0.85f, 1.0f);
    float Intensity = 2.4f;
    EBillboardStyle Style = EBillboardStyle::RingBeacon;
    float SoftFadeCm = 25.0f;
};

enum class EDecalStyle : uint32
{
    EmblemRing   = 0,
    ScorchCrater = 1,
    TechGrid     = 2,
    WetPuddle    = 3
};

enum class EDecalBlendMode : uint32
{
    Translucent = 0,
    Stain       = 1,
    NormalOnly  = 2,
    Emissive    = 3
};

struct FDecalData
{
    FMatrix InvDecalMatrix = FMatrix::Identity();
    FVector DecalUp = FVector::UpVector();
    FVector Color = FVector(0.95f, 0.72f, 0.25f);
    float Opacity = 0.85f;
    float Roughness = 0.25f;
    float Metallic = 0.1f;
    EDecalStyle Style = EDecalStyle::EmblemRing;
    EDecalBlendMode BlendMode = EDecalBlendMode::Translucent;
    int32 SortOrder = 0;
    FRHITextureRef AlbedoTexture;
    FRHITextureRef NormalTexture;
    FRHITextureRef ORMTexture;
    FString AlbedoTexturePath;
    FString NormalTexturePath;
    FString ORMTexturePath;
};

enum class ETranslucentShape : uint32
{
    CrystalSphere = 0,
    GlassPanel    = 1,
    EnergyCube    = 2
};

struct FTranslucentObjectData
{
    FMatrix LocalToWorld = FMatrix::Identity();
    FVector WorldPosition = FVector::ZeroVector();
    FVector BaseColor = FVector(0.35f, 0.85f, 1.0f);
    float Opacity = 0.42f;
    float Roughness = 0.08f;
    float IOR = 1.45f;
    float EmissiveIntensity = 0.35f;
    ETranslucentShape Shape = ETranslucentShape::CrystalSphere;
    TSharedPtr<UStaticMesh> Mesh; // Optional data-driven asset mesh
};

enum class ESkeletalAnimClip : uint32
{
    IdleBreathing = 0,
    WalkCycle     = 1,
    WaveGreeting  = 2
};

enum class ESkeletalAnimMode : uint8
{
    SingleClip   = 0,
    Sequencer    = 1,
    StateMachine = 2
};

struct FSkeletalPoseEval
{
    bool bUseExplicitPose = false;
    uint32 ClipA = 0;
    float TimeA = 0.0f;
    bool bLoopA = true;
    uint32 ClipB = 0;
    float TimeB = 0.0f;
    bool bLoopB = true;
    float BlendAlpha = 0.0f;
};

struct FSkeletalMeshData
{
    FMatrix LocalToWorld = FMatrix::Identity();
    FMatrix PrevLocalToWorld = FMatrix::Identity();
    FVector BaseColor = FVector(0.76f, 0.78f, 0.84f);
    float Metallic = 0.65f;
    float Roughness = 0.32f;
    float AnimSpeed = 1.0f;
    ESkeletalAnimClip AnimClip = ESkeletalAnimClip::WaveGreeting;
    TSharedPtr<UStaticMesh> Mesh; // Optional data-driven skeletal mesh asset (Assimp bones/animations)
    uint32 ClipIndex = 0;
    FSkeletalPoseEval PoseEval;
};

struct FVegetationClusterData
{
    FMatrix LocalToWorld = FMatrix::Identity();
    FMatrix PrevLocalToWorld = FMatrix::Identity();
    FVector BaseColor = FVector(0.14f, 0.36f, 0.12f);
    FVector TipColor = FVector(0.38f, 0.68f, 0.20f);
    float WindStrength = 14.0f;
    float WindSpeed = 1.8f;
    float Roughness = 0.52f;
    FVector2D WindDirection{ 1.0f, 0.35f };
    TSharedPtr<UStaticMesh> Mesh; // Optional data-driven foliage mesh asset (GPU Instancing)
};

struct FSceneView
{
    FIntPoint ViewportSize{ 1280, 720 };
    FVector CameraPosition = FVector(-480.0f, 0.0f, 220.0f);
    FMatrix ViewMatrix = FMatrix::Identity();
    FMatrix ProjMatrix = FMatrix::Identity();
    FMatrix ViewProjMatrix = FMatrix::Identity();
    FMatrix InvViewProjMatrix = FMatrix::Identity();
    FMatrix PrevViewProjMatrix = FMatrix::Identity();
    FMatrix ViewProjMatrixUnjittered = FMatrix::Identity();
    FMatrix InvViewProjMatrixUnjittered = FMatrix::Identity();
    FMatrix PrevViewProjMatrixUnjittered = FMatrix::Identity();
    FVector2D JitterOffset{ 0.0f, 0.0f };     // Current frame NDC offset
    FVector2D PrevJitterOffset{ 0.0f, 0.0f }; // Previous frame NDC offset
    float NearZ = 10.0f;
    float FarZ = 12000.0f;
    float TimeSeconds = 0.0f;
    float PrevTimeSeconds = 0.0f;
    uint32 JitterFrameIndex = 0;
};

struct FGBufferTargets
{
    FRDGTextureHandle GBufferA;     // R8G8B8A8_UNORM: RGB=BaseColor, A=Metallic
    FRDGTextureHandle GBufferB;     // R16G16B16A16_UNORM: RG=OctNormal, B=Roughness, A=Specular
    FRDGTextureHandle GBufferC;     // R16G16B16A16_SFLOAT: RGB=HDR Emissive, A=AO
    FRDGTextureHandle SceneDepth;   // D32_SFLOAT (Reversed-Z)
    FRDGTextureHandle MotionVector; // R16G16_SFLOAT: Screen-space velocity
};

class FScene
{
public:
    TArray<TSharedPtr<FPrimitiveSceneProxy>> Primitives;
    FDirectionalLightData DirectionalLight;
    TArray<FPointLightData> PointLights;
    FSkyAtmosphereData SkyAtmosphere;
    TArray<FParticleEmitterData> ParticleEmitters;
    TArray<FBillboardData> Billboards;
    TArray<FDecalData> Decals;
    TArray<FTranslucentObjectData> TranslucentObjects;
    TArray<FSkeletalMeshData> SkeletalMeshes;
    TArray<FVegetationClusterData> VegetationClusters;
    FBox SceneBounds;

    // Deep-copies per-primitive transform/visibility proxies so RT never races with GT writes
    FScene CaptureRenderSnapshot(bool bIncludePointLights = true) const
    {
        FScene Snap;
        Snap.Primitives.reserve(Primitives.size());
        for (const auto& P : Primitives)
        {
            if (P)
            {
                Snap.Primitives.push_back(std::make_shared<FPrimitiveSceneProxy>(*P));
            }
        }
        Snap.DirectionalLight = DirectionalLight;
        if (bIncludePointLights)
        {
            Snap.PointLights = PointLights;
        }
        Snap.SkyAtmosphere = SkyAtmosphere;
        Snap.ParticleEmitters = ParticleEmitters;
        Snap.Billboards = Billboards;
        Snap.Decals = Decals;
        Snap.TranslucentObjects = TranslucentObjects;
        Snap.SkeletalMeshes = SkeletalMeshes;
        Snap.VegetationClusters = VegetationClusters;
        Snap.SceneBounds = SceneBounds;
        return Snap;
    }

    FSceneGeometryStats ComputeGeometryStats() const
    {
        FSceneGeometryStats Stats;
        std::unordered_set<const UStaticMesh*> SeenMeshes;

        auto AccumulateMesh = [&](const UStaticMesh* Mesh, bool bVisible)
        {
            if (!Mesh || !Mesh->IsValid())
            {
                return;
            }
            const auto& LOD0 = Mesh->RenderData.LODs[0];
            const uint64 Tris = static_cast<uint64>(LOD0.Indices.size() / 3);
            const uint64 Verts = static_cast<uint64>(LOD0.Vertices.size());
            const uint64 Meshlets = static_cast<uint64>(LOD0.Meshlets.size());

            ++Stats.TotalInstances;
            Stats.TotalTriangles += Tris;
            Stats.TotalVertices += Verts;
            Stats.TotalMeshlets += Meshlets;

            if (bVisible)
            {
                ++Stats.VisibleInstances;
                Stats.VisibleTriangles += Tris;
            }

            if (SeenMeshes.insert(Mesh).second)
            {
                Stats.UniqueMeshVertices += Verts;
            }
        };

        for (const auto& P : Primitives)
        {
            if (P)
            {
                AccumulateMesh(P->Mesh.get(), P->bVisible);
            }
        }
        for (const auto& Skel : SkeletalMeshes)
        {
            AccumulateMesh(Skel.Mesh.get(), true);
        }
        for (const auto& Veg : VegetationClusters)
        {
            AccumulateMesh(Veg.Mesh.get(), true);
        }
        for (const auto& Tr : TranslucentObjects)
        {
            AccumulateMesh(Tr.Mesh.get(), true);
        }

        return Stats;
    }
};
