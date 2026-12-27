#pragma once

#include "CoreMinimal.h"
#include "Math/UnicornMath.h"
#include "StaticMesh.h"
#include "RDGBuilder.h"

struct FPrimitiveSceneProxy
{
    FString Name;
    TSharedPtr<UStaticMesh> Mesh;
    FMatrix LocalToWorld = FMatrix::Identity();
    FMatrix PrevLocalToWorld = FMatrix::Identity();
    bool bCastShadow = true;
    bool bVisible = true;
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

struct FSceneView
{
    FIntPoint ViewportSize{ 1280, 720 };
    FVector CameraPosition = FVector(-480.0f, 0.0f, 220.0f);
    FMatrix ViewMatrix = FMatrix::Identity();
    FMatrix ProjMatrix = FMatrix::Identity();
    FMatrix ViewProjMatrix = FMatrix::Identity();
    FMatrix InvViewProjMatrix = FMatrix::Identity();
    FMatrix PrevViewProjMatrix = FMatrix::Identity();
    float NearZ = 10.0f;
    float FarZ = 12000.0f;
    float TimeSeconds = 0.0f;
};

struct FGBufferTargets
{
    FRDGTextureHandle GBufferA;     // R8G8B8A8_UNORM: RGB=BaseColor, A=Metallic
    FRDGTextureHandle GBufferB;     // R16G16B16A16_UNORM: RG=OctNormal, B=Roughness, A=Specular
    FRDGTextureHandle GBufferC;     // R8G8B8A8_UNORM: R=AO, G=ShadingModelID, BA=CustomData
    FRDGTextureHandle SceneDepth;   // D32_SFLOAT (Reversed-Z)
    FRDGTextureHandle MotionVector; // R16G16_SFLOAT: Screen-space velocity
};

class FScene
{
public:
    TArray<TSharedPtr<FPrimitiveSceneProxy>> Primitives;
    FDirectionalLightData DirectionalLight;
    TArray<FPointLightData> PointLights;
    FBox SceneBounds;
};
