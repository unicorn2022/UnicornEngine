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
    uint64 VisibleMeshlets    = 0;
    uint32 TotalClusters      = 0;
    uint32 VisibleClusters    = 0;
    uint32 CulledClusters     = 0;
    bool   bHasGpuCullStats   = false;
};

struct FInstanceMaterialOverride
{
    FVector HitFlashColor = FVector(1.0f, 1.0f, 1.0f);
    float HitFlashStrength = 0.0f;
    FVector RimEmissiveColor = FVector(0.25f, 0.85f, 1.0f);
    float RimEmissiveStrength = 0.0f;
    float DissolveAmount = 0.0f;
    float OcclusionFade = 1.0f;
    float FogBias = 0.0f;
    bool bDirty = false;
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
    FInstanceMaterialOverride MaterialOverride;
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

enum class EParticleEmitterStyle : uint32
{
    AmbientEmbers   = 0,
    VortexSwirl     = 1,
    RadialFountain  = 2,
    OrbitalHalo     = 3,
    FallingStardust = 4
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
    EParticleEmitterStyle Style = EParticleEmitterStyle::AmbientEmbers;
    bool bBurst = false;
    float BurstTimeSec = 0.0f;
    float BurstDurationSec = 0.35f;
};

struct FRibbonTrailData
{
    TArray<FVector> Points;
    FVector Color = FVector(0.35f, 0.85f, 1.0f);
    float WidthCm = 14.0f;
    float Intensity = 3.0f;
    float LifetimeSec = 0.5f;
    float AgeSec = 0.0f;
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
    float LifetimeSec = 0.0f; // 0 = persistent, >0 = auto-fading dynamic decal (M30-2)
    float AgeSec = 0.0f;
};

enum class ETranslucentShape : uint32
{
    CrystalSphere   = 0,
    GlassPanel      = 1,
    EnergyCube      = 2,
    VfxBeamCylinder = 3,
    VfxFireVortex   = 4,
    VfxRuneRing     = 5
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
    uint64 InstanceId = 0;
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
    FIntPoint RenderSize{ 1280, 720 };
    FIntPoint DisplaySize{ 1280, 720 };
    float MipLodBias = 0.0f;
    uint32 HaltonPhaseCount = 16;
    bool bResetTemporalHistory = false;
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
    FRDGTextureHandle GBufferA;     // R8G8B8A8_UNORM: RGB=BaseColor, A=Metallic (RDG: GBuffer_AlbedoMetallic)
    FRDGTextureHandle GBufferB;     // R16G16B16A16_UNORM: RG=OctNormal, B=Roughness, A=ShadingModel/ClearCoat (RDG: GBuffer_NormalRoughness)
    FRDGTextureHandle GBufferC;     // R16G16B16A16_SFLOAT: RGB=HDR Emissive, A=AO (RDG: GBuffer_EmissiveAO)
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
    TArray<FRibbonTrailData> Ribbons;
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
        Snap.Ribbons = Ribbons;
        Snap.Billboards = Billboards;
        Snap.Decals = Decals;
        Snap.TranslucentObjects = TranslucentObjects;
        Snap.SkeletalMeshes = SkeletalMeshes;
        Snap.VegetationClusters = VegetationClusters;
        Snap.SceneBounds = SceneBounds;
        return Snap;
    }

    FSceneGeometryStats ComputeGeometryStats(const FSceneView* View = nullptr) const
    {
        FSceneGeometryStats Stats;
        std::unordered_set<const UStaticMesh*> SeenMeshes;

        struct FFrustumPlane { FVector N; float D = 0.0f; };
        FFrustumPlane Planes[6]{};
        bool bHasFrustum = false;
        if (View)
        {
            const auto& M = View->ViewProjMatrixUnjittered.M;
            auto Row = [&](int r) -> FVector4 { return FVector4(M[0][r], M[1][r], M[2][r], M[3][r]); };
            const FVector4 R0 = Row(0), R1 = Row(1), R2 = Row(2), R3 = Row(3);
            const FVector4 Raw[6] = {
                FVector4(R3.X + R0.X, R3.Y + R0.Y, R3.Z + R0.Z, R3.W + R0.W), // Left
                FVector4(R3.X - R0.X, R3.Y - R0.Y, R3.Z - R0.Z, R3.W - R0.W), // Right
                FVector4(R3.X + R1.X, R3.Y + R1.Y, R3.Z + R1.Z, R3.W + R1.W), // Bottom
                FVector4(R3.X - R1.X, R3.Y - R1.Y, R3.Z - R1.Z, R3.W - R1.W), // Top
                FVector4(R2.X,        R2.Y,        R2.Z,        R2.W),        // Far (Reversed-Z: z >= 0)
                FVector4(R3.X - R2.X, R3.Y - R2.Y, R3.Z - R2.Z, R3.W - R2.W)  // Near (Reversed-Z: z <= w)
            };
            bHasFrustum = true;
            for (int i = 0; i < 6; ++i)
            {
                const float Len = std::sqrt(Raw[i].X * Raw[i].X + Raw[i].Y * Raw[i].Y + Raw[i].Z * Raw[i].Z);
                if (Len > 1e-6f)
                {
                    Planes[i].N = FVector(Raw[i].X / Len, Raw[i].Y / Len, Raw[i].Z / Len);
                    Planes[i].D = Raw[i].W / Len;
                }
                else
                {
                    bHasFrustum = false;
                    break;
                }
            }
        }

        auto SphereInFrustum = [&](const FVector& CenterW, float RadiusW) -> bool
        {
            if (!bHasFrustum) return true;
            for (int i = 0; i < 6; ++i)
            {
                if (FVector::DotProduct(Planes[i].N, CenterW) + Planes[i].D < -RadiusW)
                    return false;
            }
            return true;
        };

        auto AccumulateMesh = [&](const UStaticMesh* Mesh, const FMatrix& LocalToWorld, bool bVisible)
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

            if (SeenMeshes.insert(Mesh).second)
            {
                Stats.UniqueMeshVertices += Verts;
            }

            if (!bVisible)
            {
                return;
            }

            if (bHasFrustum && !LOD0.Meshlets.empty())
            {
                const auto& M = LocalToWorld.M;
                const float Sx = std::sqrt(M[0][0]*M[0][0] + M[0][1]*M[0][1] + M[0][2]*M[0][2]);
                const float Sy = std::sqrt(M[1][0]*M[1][0] + M[1][1]*M[1][1] + M[1][2]*M[1][2]);
                const float Sz = std::sqrt(M[2][0]*M[2][0] + M[2][1]*M[2][1] + M[2][2]*M[2][2]);
                const float MaxScale = std::max({ Sx, Sy, Sz, 1e-4f });

                uint64 InstVisMeshlets = 0;
                uint64 InstVisTris = 0;
                for (const auto& ML : LOD0.Meshlets)
                {
                    const FVector CenterW = LocalToWorld.TransformPosition(FVector(ML.BoundsCenter[0], ML.BoundsCenter[1], ML.BoundsCenter[2]));
                    const float RadiusW = ML.BoundsRadius * MaxScale;
                    if (!SphereInFrustum(CenterW, RadiusW))
                        continue;

                    if (ML.ConeCutoff < 0.999f)
                    {
                        const FVector ApexW = LocalToWorld.TransformPosition(FVector(ML.ConeApex[0], ML.ConeApex[1], ML.ConeApex[2]));
                        const FVector AxisW = LocalToWorld.TransformVector(FVector(ML.ConeAxis[0], ML.ConeAxis[1], ML.ConeAxis[2])).GetSafeNormal();
                        const FVector ViewDir = (ApexW - View->CameraPosition).GetSafeNormal();
                        if (FVector::DotProduct(ViewDir, AxisW) >= ML.ConeCutoff)
                            continue;
                    }

                    ++InstVisMeshlets;
                    InstVisTris += static_cast<uint64>(ML.TriangleCount);
                }

                Stats.VisibleMeshlets += InstVisMeshlets;
                Stats.VisibleTriangles += InstVisTris;
                if (InstVisMeshlets > 0)
                {
                    ++Stats.VisibleInstances;
                }
            }
            else if (bHasFrustum && Mesh->RenderData.LocalBounds.bIsValid)
            {
                const FVector LocalCenter = (Mesh->RenderData.LocalBounds.Min + Mesh->RenderData.LocalBounds.Max) * 0.5f;
                const FVector LocalExt = (Mesh->RenderData.LocalBounds.Max - Mesh->RenderData.LocalBounds.Min) * 0.5f;
                const auto& M = LocalToWorld.M;
                const float Sx = std::sqrt(M[0][0]*M[0][0] + M[0][1]*M[0][1] + M[0][2]*M[0][2]);
                const float Sy = std::sqrt(M[1][0]*M[1][0] + M[1][1]*M[1][1] + M[1][2]*M[1][2]);
                const float Sz = std::sqrt(M[2][0]*M[2][0] + M[2][1]*M[2][1] + M[2][2]*M[2][2]);
                const float MaxScale = std::max({ Sx, Sy, Sz, 1e-4f });
                const FVector CenterW = LocalToWorld.TransformPosition(LocalCenter);
                const float RadiusW = LocalExt.Size() * MaxScale;
                if (SphereInFrustum(CenterW, RadiusW))
                {
                    ++Stats.VisibleInstances;
                    Stats.VisibleTriangles += Tris;
                    Stats.VisibleMeshlets += Meshlets;
                }
            }
            else
            {
                ++Stats.VisibleInstances;
                Stats.VisibleTriangles += Tris;
                Stats.VisibleMeshlets += Meshlets;
            }
        };

        for (const auto& P : Primitives)
        {
            if (P)
            {
                AccumulateMesh(P->Mesh.get(), P->LocalToWorld, P->bVisible);
            }
        }
        for (const auto& Skel : SkeletalMeshes)
        {
            AccumulateMesh(Skel.Mesh.get(), Skel.LocalToWorld, true);
        }
        for (const auto& Veg : VegetationClusters)
        {
            AccumulateMesh(Veg.Mesh.get(), Veg.LocalToWorld, true);
        }
        for (const auto& Tr : TranslucentObjects)
        {
            AccumulateMesh(Tr.Mesh.get(), Tr.LocalToWorld, true);
        }

        return Stats;
    }
};
