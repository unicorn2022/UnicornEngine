#include "PhysicsScene.h"

#include <algorithm>
#include <cmath>
#include <limits>

namespace
{
    FVector ExtractTranslation(const FMatrix& M)
    {
        return FVector(M.M[3][0], M.M[3][1], M.M[3][2]);
    }

    void ExtractOrthonormalAxes(const FMatrix& M, FVector& OutX, FVector& OutY, FVector& OutZ)
    {
        OutX = FVector(M.M[0][0], M.M[0][1], M.M[0][2]).GetSafeNormal();
        OutY = FVector(M.M[1][0], M.M[1][1], M.M[1][2]).GetSafeNormal();
        OutZ = FVector(M.M[2][0], M.M[2][1], M.M[2][2]).GetSafeNormal();
    }

    bool RaySphere(const FVector& RO, const FVector& RD, const FVector& Center, float Radius, float MaxT, float& OutT, FVector& OutNormal)
    {
        const FVector OC = RO - Center;
        const float B = FVector::DotProduct(OC, RD);
        const float C = FVector::DotProduct(OC, OC) - Radius * Radius;
        const float Disc = B * B - C;
        if (Disc < 0.0f) return false;
        const float SqrtD = std::sqrt(Disc);
        float T = -B - SqrtD;
        if (T < 0.0f) T = -B + SqrtD;
        if (T < 0.0f || T > MaxT) return false;
        OutT = T;
        OutNormal = (RO + RD * T - Center).GetSafeNormal();
        return true;
    }

    bool RayOBB(const FVector& RO, const FVector& RD, const FMatrix& Transform, const FVector& HalfExt, float MaxT, float& OutT, FVector& OutNormal)
    {
        FVector AX, AY, AZ;
        ExtractOrthonormalAxes(Transform, AX, AY, AZ);
        const FVector Center = ExtractTranslation(Transform);
        const FVector Delta = Center - RO;
        const FVector Axes[3] = { AX, AY, AZ };
        const float Ext[3] = { std::max(0.0f, HalfExt.X), std::max(0.0f, HalfExt.Y), std::max(0.0f, HalfExt.Z) };

        float TMin = 0.0f;
        float TMax = MaxT;
        FVector HitN(0.0f, 0.0f, 1.0f);

        for (int i = 0; i < 3; ++i)
        {
            const float E = FVector::DotProduct(Axes[i], Delta);
            const float F = FVector::DotProduct(Axes[i], RD);
            if (std::abs(F) > 1e-6f)
            {
                float T1 = (E + Ext[i]) / F;
                float T2 = (E - Ext[i]) / F;
                FVector N1 = Axes[i];
                if (T1 > T2)
                {
                    std::swap(T1, T2);
                    N1 = Axes[i] * -1.0f;
                }
                if (T1 > TMin)
                {
                    TMin = T1;
                    HitN = N1;
                }
                if (T2 < TMax) TMax = T2;
                if (TMin > TMax) return false;
            }
            else if (-E - Ext[i] > 0.0f || -E + Ext[i] < 0.0f)
            {
                return false;
            }
        }
        OutT = TMin;
        OutNormal = HitN;
        return true;
    }

    bool RayCylinderInfiniteSegment(
        const FVector& RO, const FVector& RD,
        const FVector& A, const FVector& B, float Radius,
        float MaxT, float& OutT, FVector& OutNormal)
    {
        const FVector AB = B - A;
        const float ABLenSq = FVector::DotProduct(AB, AB);
        if (ABLenSq < 1e-6f) return false;
        const FVector Axis = AB * (1.0f / std::sqrt(ABLenSq));
        const FVector AO = RO - A;
        const FVector DPerp = RD - Axis * FVector::DotProduct(RD, Axis);
        const FVector APerp = AO - Axis * FVector::DotProduct(AO, Axis);
        const float K2 = FVector::DotProduct(DPerp, DPerp);
        const float K1 = FVector::DotProduct(DPerp, APerp);
        const float K0 = FVector::DotProduct(APerp, APerp) - Radius * Radius;
        if (K2 < 1e-8f) return false;
        const float Disc = K1 * K1 - K2 * K0;
        if (Disc < 0.0f) return false;
        const float SqrtD = std::sqrt(Disc);
        const float T = (-K1 - SqrtD) / K2;
        if (T < 0.0f || T > MaxT) return false;
        const FVector HitP = RO + RD * T;
        const float Proj = FVector::DotProduct(HitP - A, Axis);
        if (Proj < 0.0f || Proj * Proj > ABLenSq) return false;
        OutT = T;
        OutNormal = (HitP - (A + Axis * Proj)).GetSafeNormal();
        return true;
    }

    bool RayCapsule(const FVector& RO, const FVector& RD, const FMatrix& Transform, float Radius, float HalfHeight, float MaxT, float& OutT, FVector& OutNormal)
    {
        FVector AX, AY, AZ;
        ExtractOrthonormalAxes(Transform, AX, AY, AZ);
        const FVector C = ExtractTranslation(Transform);
        const FVector A = C - AZ * HalfHeight;
        const FVector B = C + AZ * HalfHeight;

        bool bHit = false;
        float BestT = MaxT;
        FVector BestN(0.0f, 0.0f, 1.0f);
        float T = 0.0f;
        FVector N;

        if (RayCylinderInfiniteSegment(RO, RD, A, B, Radius, BestT, T, N))
        {
            bHit = true; BestT = T; BestN = N;
        }
        if (RaySphere(RO, RD, A, Radius, BestT, T, N))
        {
            bHit = true; BestT = T; BestN = N;
        }
        if (RaySphere(RO, RD, B, Radius, BestT, T, N))
        {
            bHit = true; BestT = T; BestN = N;
        }
        if (bHit)
        {
            OutT = BestT;
            OutNormal = BestN;
        }
        return bHit;
    }

    bool RayPlaneBounded(const FVector& RO, const FVector& RD, const FMatrix& Transform, const FVector& HalfExt, const FVector& LocalNormal, float MaxT, float& OutT, FVector& OutNormal)
    {
        FVector AX, AY, AZ;
        ExtractOrthonormalAxes(Transform, AX, AY, AZ);
        const FVector N = (AX * LocalNormal.X + AY * LocalNormal.Y + AZ * LocalNormal.Z).GetSafeNormal();
        const float Denom = FVector::DotProduct(RD, N);
        if (std::abs(Denom) < 1e-6f) return false;
        const FVector C = ExtractTranslation(Transform);
        const float T = FVector::DotProduct(C - RO, N) / Denom;
        if (T < 0.0f || T > MaxT) return false;
        const FVector Rel = (RO + RD * T) - C;
        if (HalfExt.X > 0.0f && std::abs(FVector::DotProduct(Rel, AX)) > HalfExt.X) return false;
        if (HalfExt.Y > 0.0f && std::abs(FVector::DotProduct(Rel, AY)) > HalfExt.Y) return false;
        OutT = T;
        OutNormal = (Denom < 0.0f) ? N : (N * -1.0f);
        return true;
    }

    float PointToSegmentDistSq(const FVector& P, const FVector& A, const FVector& B)
    {
        const FVector AB = B - A;
        const float LenSq = FVector::DotProduct(AB, AB);
        if (LenSq < 1e-6f) return FVector::DotProduct(P - A, P - A);
        const float T = std::clamp(FVector::DotProduct(P - A, AB) / LenSq, 0.0f, 1.0f);
        const FVector D = P - (A + AB * T);
        return FVector::DotProduct(D, D);
    }
}

FPhysicsBodyHandle FGeometricPhysicsScene::AddBody(const FPhysicsBodyDesc& Desc)
{
    const FPhysicsBodyHandle Id = NextHandle++;
    Bodies.emplace(Id, FBodyEntry{ Desc, Desc.InitialTransform });
    return Id;
}

void FGeometricPhysicsScene::RemoveBody(FPhysicsBodyHandle Handle)
{
    Bodies.erase(Handle);
}

void FGeometricPhysicsScene::SetBodyTransform(FPhysicsBodyHandle Handle, const FMatrix& Transform)
{
    auto It = Bodies.find(Handle);
    if (It != Bodies.end())
    {
        It->second.Transform = Transform;
    }
}

FMatrix FGeometricPhysicsScene::GetBodyTransform(FPhysicsBodyHandle Handle) const
{
    const auto It = Bodies.find(Handle);
    return (It != Bodies.end()) ? It->second.Transform : FMatrix::Identity();
}

bool FGeometricPhysicsScene::Raycast(
    const FVector& Origin,
    const FVector& Direction,
    float MaxDistance,
    FRaycastHit& OutHit,
    uint32 LayerMask) const
{
    const FVector RD = Direction.GetSafeNormal();
    if (RD.Size() < 0.5f || MaxDistance <= 0.0f) return false;

    bool bFound = false;
    float BestT = MaxDistance;
    FRaycastHit BestHit{};

    for (const auto& [Handle, Entry] : Bodies)
    {
        if ((Entry.Desc.LayerMask & LayerMask) == 0u) continue;
        float T = 0.0f;
        FVector N;
        bool bHit = false;
        switch (Entry.Desc.Shape)
        {
        case EPhysicsShapeType::Sphere:
            bHit = RaySphere(Origin, RD, ExtractTranslation(Entry.Transform), Entry.Desc.Radius, BestT, T, N);
            break;
        case EPhysicsShapeType::Box:
            bHit = RayOBB(Origin, RD, Entry.Transform, Entry.Desc.BoxHalfExtents, BestT, T, N);
            break;
        case EPhysicsShapeType::Capsule:
            bHit = RayCapsule(Origin, RD, Entry.Transform, Entry.Desc.Radius, Entry.Desc.HalfHeight, BestT, T, N);
            break;
        case EPhysicsShapeType::Plane:
            bHit = RayPlaneBounded(Origin, RD, Entry.Transform, Entry.Desc.BoxHalfExtents, Entry.Desc.PlaneNormal, BestT, T, N);
            break;
        }
        if (bHit && T < BestT)
        {
            bFound = true;
            BestT = T;
            BestHit.BodyHandle = Handle;
            BestHit.UserTag = Entry.Desc.UserTag;
            BestHit.Distance = T;
            BestHit.Position = Origin + RD * T;
            BestHit.Normal = N;
        }
    }

    if (bFound) OutHit = BestHit;
    return bFound;
}

void FGeometricPhysicsScene::SphereOverlap(
    const FVector& Center,
    float Radius,
    TArray<FPhysicsBodyHandle>& OutHandles,
    uint32 LayerMask) const
{
    OutHandles.clear();
    if (Radius < 0.0f) return;

    for (const auto& [Handle, Entry] : Bodies)
    {
        if ((Entry.Desc.LayerMask & LayerMask) == 0u) continue;
        const FVector C = ExtractTranslation(Entry.Transform);
        bool bOverlap = false;
        switch (Entry.Desc.Shape)
        {
        case EPhysicsShapeType::Sphere:
        {
            const float RSum = Radius + Entry.Desc.Radius;
            bOverlap = FVector::DotProduct(Center - C, Center - C) <= RSum * RSum;
            break;
        }
        case EPhysicsShapeType::Box:
        {
            FVector AX, AY, AZ;
            ExtractOrthonormalAxes(Entry.Transform, AX, AY, AZ);
            const FVector Rel = Center - C;
            const float Dx = std::max(0.0f, std::abs(FVector::DotProduct(Rel, AX)) - Entry.Desc.BoxHalfExtents.X);
            const float Dy = std::max(0.0f, std::abs(FVector::DotProduct(Rel, AY)) - Entry.Desc.BoxHalfExtents.Y);
            const float Dz = std::max(0.0f, std::abs(FVector::DotProduct(Rel, AZ)) - Entry.Desc.BoxHalfExtents.Z);
            bOverlap = (Dx * Dx + Dy * Dy + Dz * Dz) <= Radius * Radius;
            break;
        }
        case EPhysicsShapeType::Capsule:
        {
            FVector AX, AY, AZ;
            ExtractOrthonormalAxes(Entry.Transform, AX, AY, AZ);
            const FVector A = C - AZ * Entry.Desc.HalfHeight;
            const FVector B = C + AZ * Entry.Desc.HalfHeight;
            const float RSum = Radius + Entry.Desc.Radius;
            bOverlap = PointToSegmentDistSq(Center, A, B) <= RSum * RSum;
            break;
        }
        case EPhysicsShapeType::Plane:
        {
            FVector AX, AY, AZ;
            ExtractOrthonormalAxes(Entry.Transform, AX, AY, AZ);
            const FVector N = (AX * Entry.Desc.PlaneNormal.X + AY * Entry.Desc.PlaneNormal.Y + AZ * Entry.Desc.PlaneNormal.Z).GetSafeNormal();
            bOverlap = std::abs(FVector::DotProduct(Center - C, N)) <= Radius;
            break;
        }
        }
        if (bOverlap) OutHandles.push_back(Handle);
    }
}
