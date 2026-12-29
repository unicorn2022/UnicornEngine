#include "DemoSceneHelpers.h"
#include "World.h"

void FDemoSceneHelpers::PopulateDefaultDemoEffects(UWorld& World)
{
    if (World.RootEffectsFolderId == 0) return;

    const FVector Half = (World.SceneBounds.Max - World.SceneBounds.Min) * 0.5f;
    const float SpanX = std::min(Half.X * 0.65f, 800.0f);
    const float SpanY = std::min(Half.Y * 0.72f, 1100.0f);
    const float MinZ = World.SceneBounds.Min.Z + 30.0f;
    const float MaxZ = std::min(World.SceneBounds.Max.Z - 40.0f, MinZ + 780.0f);
    const FVector PartCenter(World.SceneCenter.X, World.SceneCenter.Y, (MinZ + std::max(MinZ + 100.0f, MaxZ)) * 0.5f);
    const FVector PartExtent(std::max(100.0f, SpanX), std::max(100.0f, SpanY), std::max(80.0f, (std::max(MinZ + 100.0f, MaxZ) - MinZ) * 0.5f));

    if (FSceneNode* Emitter = World.CreateNode("中庭浮尘与火烬", ESceneNodeType::ParticleEmitter, World.RootEffectsFolderId))
    {
        Emitter->Transform.Position = PartCenter;
        Emitter->ParticleSpawnExtent = PartExtent;
        Emitter->ParticleCount = 1024;
        Emitter->ParticleEmission = 1.8f;
        Emitter->ParticleSizeScale = 1.0f;
        Emitter->ParticleSimSpeed = 1.0f;
        Emitter->ParticleSoftFadeCm = 35.0f;
        Emitter->ParticleColorA = FVector(1.0f, 0.55f, 0.16f);
        Emitter->ParticleColorB = FVector(0.82f, 0.90f, 1.0f);
        Emitter->bRemovable = true;
    }

    const float BBZ = World.SceneBounds.Min.Z + (World.bIsLargeInterior ? 260.0f : World.SceneRadius * 0.6f);
    const float BBOffX = World.bIsLargeInterior ? -160.0f : -World.SceneRadius * 0.4f;
    const float BBOffY = World.bIsLargeInterior ? -280.0f : World.SceneRadius * 0.2f;
    if (FSceneNode* BB1 = World.CreateNode("中庭公告牌_01", ESceneNodeType::Billboard, World.RootEffectsFolderId))
    {
        BB1->Transform.Position = FVector(World.SceneCenter.X + BBOffX, World.SceneCenter.Y + BBOffY, BBZ);
        BB1->BillboardColor = FVector(1.0f, 0.78f, 0.30f);
        BB1->BillboardIntensity = 2.6f;
        BB1->BillboardSize = FVector2D(58.0f, 58.0f);
        BB1->BillboardStyle = EBillboardStyle::RingBeacon;
        BB1->BillboardSoftFadeCm = 25.0f;
        BB1->bRemovable = true;
    }
    if (FSceneNode* BB2 = World.CreateNode("中庭公告牌_02", ESceneNodeType::Billboard, World.RootEffectsFolderId))
    {
        BB2->Transform.Position = FVector(World.SceneCenter.X - BBOffX, World.SceneCenter.Y + BBOffY + (World.bIsLargeInterior ? 420.0f : 0.0f), BBZ + 70.0f);
        BB2->BillboardColor = FVector(0.32f, 0.86f, 1.0f);
        BB2->BillboardIntensity = 2.8f;
        BB2->BillboardSize = FVector2D(64.0f, 64.0f);
        BB2->BillboardStyle = EBillboardStyle::StarFlare;
        BB2->BillboardSoftFadeCm = 25.0f;
        BB2->bRemovable = true;
    }

    // Default ground decals (emblem ring + wet puddle)
    const float GroundZ = World.SceneBounds.Min.Z + 5.0f;
    if (FSceneNode* D1 = World.CreateNode("中庭地面纹章贴花", ESceneNodeType::Decal, World.RootEffectsFolderId))
    {
        D1->Transform.Position = FVector(World.SceneCenter.X, World.SceneCenter.Y + (World.bIsLargeInterior ? -260.0f : 0.0f), GroundZ);
        D1->DecalHalfExtents = FVector(135.0f, 135.0f, 60.0f);
        D1->DecalColor = FVector(0.95f, 0.72f, 0.25f);
        D1->DecalOpacity = 0.85f;
        D1->DecalRoughness = 0.28f;
        D1->DecalMetallic = 0.35f;
        D1->DecalStyle = EDecalStyle::EmblemRing;
        D1->bRemovable = true;
    }
    if (FSceneNode* D2 = World.CreateNode("中庭潮湿水渍贴花", ESceneNodeType::Decal, World.RootEffectsFolderId))
    {
        D2->Transform.Position = FVector(World.SceneCenter.X + (World.bIsLargeInterior ? 65.0f : 120.0f), World.SceneCenter.Y + (World.bIsLargeInterior ? 120.0f : 80.0f), GroundZ);
        D2->DecalHalfExtents = FVector(160.0f, 140.0f, 55.0f);
        D2->DecalColor = FVector(0.18f, 0.22f, 0.28f);
        D2->DecalOpacity = 0.65f;
        D2->DecalRoughness = 0.06f;
        D2->DecalMetallic = 0.05f;
        D2->DecalStyle = EDecalStyle::WetPuddle;
        D2->bRemovable = true;
    }
}

void FDemoSceneHelpers::BakeDefaultLightTrack(UWorld& World, FSceneNode& Node, uint32 Index, uint32 Total)
{
    const float SafeTotal = static_cast<float>(std::max(1u, Total));
    const float Fi = static_cast<float>(Index);
    const float Duration = std::max(0.1f, World.AnimationSequence.Duration);
    const float W = (2.0f * UNICORN_PI) / Duration;
    const float SceneSpan = std::max(1.0f, static_cast<float>(World.GridSide));
    const FMatrix ParentInv = World.GetParentWorldMatrix(Node.Id).Inverted();

    FTransformTrack* Track = World.AnimationSequence.FindOrAddTrack(Node.Id, Node.Name);
    if (!Track) return;

    constexpr int32 KeyCount = 21;
    for (int32 k = 0; k < KeyCount; ++k)
    {
        const float Time = Duration * (static_cast<float>(k) / static_cast<float>(KeyCount - 1));
        FVector WorldPos = Node.Transform.Position;
        if (World.bIsLargeInterior)
        {
            const float T = Fi / SafeTotal;
            float XPos = World.SceneCenter.X;
            float YPos = World.SceneCenter.Y;
            if (World.SceneExtentY > World.SceneExtentX)
            {
                YPos = World.SceneCenter.Y + (T - 0.5f) * World.SceneExtentY * 0.78f;
                XPos = World.SceneCenter.X + std::sin(W * Time + Fi * 1.1f) * World.SceneExtentX * 0.22f;
            }
            else
            {
                XPos = World.SceneCenter.X + (T - 0.5f) * World.SceneExtentX * 0.78f;
                YPos = World.SceneCenter.Y + std::sin(W * Time + Fi * 1.1f) * World.SceneExtentY * 0.22f;
            }
            const float ZPos = World.SceneBounds.Min.Z + 220.0f + ((Index % 2 == 0) ? 0.0f : 320.0f) + std::sin(2.0f * W * Time + Fi) * 35.0f;
            WorldPos = FVector(XPos, YPos, ZPos);
        }
        else
        {
            const float RingT = static_cast<float>(Index % 4) * 0.22f + 0.35f;
            const float OrbitR = World.SceneRadius * SceneSpan * RingT * 0.72f;
            const float Turns = static_cast<float>(1u + (Index % 3u));
            const float Angle = Turns * W * Time + Fi * (2.0f * UNICORN_PI / SafeTotal);
            WorldPos = World.SceneCenter + FVector(
                std::cos(Angle) * OrbitR,
                std::sin(Angle) * OrbitR,
                World.SceneRadius * 0.28f + std::sin(2.0f * W * Time + Fi * 0.7f) * 55.0f);
        }

        FTransformComponent Tr;
        Tr.Position = ParentInv.TransformPosition(WorldPos);
        Tr.Rotation = FRotator(0.0f, 0.0f, 0.0f);
        Tr.Scale = FVector::OneVector();
        Track->AddOrUpdateKeyframe(Time, Tr, EKeyInterpMode::Linear, 1e-3f);
    }

    Node.Transform = Track->Evaluate(0.0f);
}
