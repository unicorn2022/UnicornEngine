#pragma once

#include "CoreMinimal.h"
#include "Math/UnicornMath.h"

using FPhysicsBodyHandle = uint64;

enum class EPhysicsShapeType : uint8
{
    Box = 0,
    Sphere,
    Capsule,
    Plane
};

struct FPhysicsBodyDesc
{
    EPhysicsShapeType Shape = EPhysicsShapeType::Box;
    FMatrix InitialTransform = FMatrix::Identity();
    FVector BoxHalfExtents = FVector(50.0f, 50.0f, 50.0f);
    float Radius = 40.0f;
    float HalfHeight = 80.0f; // Capsule half-segment length along local Z
    FVector PlaneNormal = FVector(0.0f, 0.0f, 1.0f);
    uint64 UserTag = 0;       // Optional FSceneNode Id or entity id for picking feedback
    uint32 LayerMask = 0xFFFFFFFFu;
    float Mass = 1.0f;
    bool bIsStatic = true;
    bool bSimulatePhysics = false;
};

struct FRaycastHit
{
    FPhysicsBodyHandle BodyHandle = 0;
    uint64 UserTag = 0;
    float Distance = 0.0f;
    FVector Position{ 0.0f, 0.0f, 0.0f };
    FVector Normal{ 0.0f, 0.0f, 1.0f };
};

// Backend-agnostic physics & collision query abstraction reserved on Engine layer (JoltPhysics ready)
class IPhysicsScene
{
public:
    virtual ~IPhysicsScene() = default;
    virtual FPhysicsBodyHandle AddBody(const FPhysicsBodyDesc& Desc) = 0;
    virtual void RemoveBody(FPhysicsBodyHandle Handle) = 0;
    virtual void SetBodyTransform(FPhysicsBodyHandle Handle, const FMatrix& Transform)
    {
        (void)Handle; (void)Transform;
    }
    virtual void StepSimulation(float DeltaSeconds) = 0;
    virtual FMatrix GetBodyTransform(FPhysicsBodyHandle Handle) const = 0;

    // Collision query interface (M29-2 / GAP-02: picking, hover highlight, AoE overlaps)
    virtual bool Raycast(
        const FVector& Origin,
        const FVector& Direction,
        float MaxDistance,
        FRaycastHit& OutHit,
        uint32 LayerMask = 0xFFFFFFFFu) const
    {
        (void)Origin; (void)Direction; (void)MaxDistance; (void)OutHit; (void)LayerMask;
        return false;
    }

    virtual void SphereOverlap(
        const FVector& Center,
        float Radius,
        TArray<FPhysicsBodyHandle>& OutHandles,
        uint32 LayerMask = 0xFFFFFFFFu) const
    {
        (void)Center; (void)Radius; (void)LayerMask;
        OutHandles.clear();
    }
};

// Zero-cost no-op physics scene
class FNullPhysicsScene final : public IPhysicsScene
{
public:
    FPhysicsBodyHandle AddBody(const FPhysicsBodyDesc& Desc) override
    {
        const FPhysicsBodyHandle Id = NextHandle++;
        Transforms.emplace(Id, Desc.InitialTransform);
        return Id;
    }

    void RemoveBody(FPhysicsBodyHandle Handle) override
    {
        Transforms.erase(Handle);
    }

    void SetBodyTransform(FPhysicsBodyHandle Handle, const FMatrix& Transform) override
    {
        Transforms[Handle] = Transform;
    }

    void StepSimulation(float /*DeltaSeconds*/) override {}

    FMatrix GetBodyTransform(FPhysicsBodyHandle Handle) const override
    {
        const auto It = Transforms.find(Handle);
        return (It != Transforms.end()) ? It->second : FMatrix::Identity();
    }

private:
    FPhysicsBodyHandle NextHandle = 1;
    TMap<FPhysicsBodyHandle, FMatrix> Transforms;
};

// Lightweight exact analytical geometric collision query backend (M29-2 / GAP-02).
class FGeometricPhysicsScene final : public IPhysicsScene
{
public:
    FPhysicsBodyHandle AddBody(const FPhysicsBodyDesc& Desc) override;
    void RemoveBody(FPhysicsBodyHandle Handle) override;
    void SetBodyTransform(FPhysicsBodyHandle Handle, const FMatrix& Transform) override;
    void StepSimulation(float DeltaSeconds) override { (void)DeltaSeconds; }
    FMatrix GetBodyTransform(FPhysicsBodyHandle Handle) const override;

    bool Raycast(
        const FVector& Origin,
        const FVector& Direction,
        float MaxDistance,
        FRaycastHit& OutHit,
        uint32 LayerMask = 0xFFFFFFFFu) const override;

    void SphereOverlap(
        const FVector& Center,
        float Radius,
        TArray<FPhysicsBodyHandle>& OutHandles,
        uint32 LayerMask = 0xFFFFFFFFu) const override;

    uint32 GetBodyCount() const { return static_cast<uint32>(Bodies.size()); }

private:
    struct FBodyEntry
    {
        FPhysicsBodyDesc Desc;
        FMatrix Transform = FMatrix::Identity();
    };

    FPhysicsBodyHandle NextHandle = 1;
    TMap<FPhysicsBodyHandle, FBodyEntry> Bodies;
};
