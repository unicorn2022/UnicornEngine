#pragma once

#include "Scene.h"
#include "PhysicsScene.h"

struct FCameraState
{
    FVector Position = FVector(-400.0f, 0.0f, 185.0f);
    float YawDeg = 0.0f;
    float PitchDeg = 6.0f;
    float FovDeg = 52.0f;
    float NearZ = 10.0f;
    float FarZ = 12000.0f;
    float MoveSpeed = 380.0f;
};

class UWorld
{
public:
    UWorld();

    bool LoadStaticMeshScene(
        const FString& ModelPath,
        uint32 InstanceCount,
        uint32 LightCount,
        class FDynamicRHI& RHI);

    void Tick(float DeltaSec, float TimeSec);
    void ResetCameraToDefault();
    FSceneView BuildSceneView(const FIntPoint& ViewportSize, float TimeSec);

    // Deep-copy scene state (proxies/lights/camera) for zero-pollution Play-In-Editor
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
    bool bAnimatePointLights = true;
    FString LoadedModelPath;
    TSharedPtr<UStaticMesh> PrimaryMesh;

private:
    FMatrix PrevViewProj = FMatrix::Identity();
    bool bHasPrevViewProj = false;
    TArray<float> BaseLightIntensities;
};
