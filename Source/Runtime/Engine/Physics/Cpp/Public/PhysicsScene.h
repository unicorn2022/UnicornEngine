#pragma once

#include "CoreMinimal.h"
#include "Math/UnicornMath.h"

using FPhysicsBodyHandle = uint64;

struct FPhysicsBodyDesc
{
    FMatrix InitialTransform = FMatrix::Identity();
    FVector BoxHalfExtents = FVector(50.0f, 50.0f, 50.0f);
    float Mass = 1.0f;
    bool bIsStatic = true;
    bool bSimulatePhysics = false;
};

// Backend-agnostic physics abstraction reserved on Engine layer (JoltPhysics ready)
class IPhysicsScene
{
public:
    virtual ~IPhysicsScene() = default;
    virtual FPhysicsBodyHandle AddBody(const FPhysicsBodyDesc& Desc) = 0;
    virtual void RemoveBody(FPhysicsBodyHandle Handle) = 0;
    virtual void StepSimulation(float DeltaSeconds) = 0;
    virtual FMatrix GetBodyTransform(FPhysicsBodyHandle Handle) const = 0;
};

// Default zero-cost no-op physics scene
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
