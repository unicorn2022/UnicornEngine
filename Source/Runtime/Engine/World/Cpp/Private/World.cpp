#include "World.h"
#include "AssetArchive.h"
#include "DynamicRHI.h"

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
        Scene.PointLights[i] = { SceneCenter, LightRadius, Col, BaseIntensity };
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

    Tick(0.0f, 0.0f);
    return true;
}

void UWorld::ResetCameraToDefault()
{
    Camera = DefaultCamera;
    bHasPrevViewProj = false;
}

void UWorld::Tick(float DeltaSec, float TimeSec)
{
    if (PhysicsScene && DeltaSec > 0.0f)
    {
        PhysicsScene->StepSimulation(DeltaSec);
    }

    const float SceneSpan = std::max(1.0f, static_cast<float>(GridSide));
    for (size_t i = 0; i < Scene.PointLights.size(); ++i)
    {
        if (i < BaseLightIntensities.size())
        {
            Scene.PointLights[i].Intensity = BaseLightIntensities[i] * PointLightIntensityScale;
        }
        if (!bAnimatePointLights && TimeSec > 0.0f)
        {
            continue;
        }
        const float Fi = static_cast<float>(i);
        if (bIsLargeInterior)
        {
            const float T = static_cast<float>(i) / static_cast<float>(std::max<size_t>(1, Scene.PointLights.size()));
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
            const float ZPos = SceneBounds.Min.Z + 220.0f + ((i % 2 == 0) ? 0.0f : 320.0f) + std::sin(TimeSec * 1.5f + Fi) * 35.0f;
            Scene.PointLights[i].Position = FVector(XPos, YPos, ZPos);
        }
        else
        {
            const float RingT = static_cast<float>(i % 4) * 0.22f + 0.35f;
            const float OrbitR = SceneRadius * SceneSpan * RingT * 0.72f;
            const float Speed = 0.55f + static_cast<float>(i % 3) * 0.22f;
            const float Angle = TimeSec * Speed + Fi * (2.0f * UNICORN_PI / std::max(1.0f, static_cast<float>(Scene.PointLights.size())));
            Scene.PointLights[i].Position = SceneCenter + FVector(
                std::cos(Angle) * OrbitR,
                std::sin(Angle) * OrbitR,
                SceneRadius * 0.28f + std::sin(TimeSec * 1.6f + Fi * 0.7f) * 55.0f);
        }
    }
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
    Copy->Scene.DirectionalLight = Scene.DirectionalLight;
    Copy->Scene.PointLights = Scene.PointLights;
    Copy->Scene.Primitives.reserve(Scene.Primitives.size());
    for (const auto& P : Scene.Primitives)
    {
        if (!P) continue;
        auto PCopy = std::make_shared<FPrimitiveSceneProxy>(*P);
        Copy->Scene.Primitives.push_back(PCopy);
    }
    return Copy;
}

void UWorld::ClearGPUResources()
{
    Scene.Primitives.clear();
    PrimaryMesh.reset();
}
