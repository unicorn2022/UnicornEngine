#include "ProceduralMeshBuilder.h"
#include "MeshProcessor.h"

#include <algorithm>
#include <cmath>

namespace
{
    constexpr float GPi = 3.14159265359f;

    void ComputeTangentFromNormal(const FVector& N, float OutTan[4])
    {
        const FVector Ref = (std::abs(N.Z) < 0.99f) ? FVector(0.0f, 0.0f, 1.0f) : FVector(1.0f, 0.0f, 0.0f);
        const FVector T = FVector::CrossProduct(Ref, N).GetSafeNormal();
        OutTan[0] = T.X; OutTan[1] = T.Y; OutTan[2] = T.Z; OutTan[3] = 1.0f;
    }

    FStaticMeshVertex MakeVert(const FVector& P, const FVector& N, float U, float V)
    {
        FStaticMeshVertex Vert;
        const FVector NN = N.GetSafeNormal();
        Vert.Position[0] = P.X; Vert.Position[1] = P.Y; Vert.Position[2] = P.Z;
        Vert.Normal[0] = NN.X;  Vert.Normal[1] = NN.Y;  Vert.Normal[2] = NN.Z;
        ComputeTangentFromNormal(NN, Vert.Tangent);
        Vert.UV[0] = U; Vert.UV[1] = V;
        return Vert;
    }

    void AppendTri(FStaticMeshLOD& LOD, uint32 A, uint32 B, uint32 C)
    {
        LOD.Indices.push_back(A);
        LOD.Indices.push_back(B);
        LOD.Indices.push_back(C);
    }

    void AppendBoxGeometry(FStaticMeshLOD& LOD, const FVector& Center, const FVector& Half)
    {
        const struct FFace { FVector N; FVector U; FVector V; } Faces[6] = {
            { { 1, 0, 0}, { 0, 1, 0}, { 0, 0, 1} },
            { {-1, 0, 0}, { 0,-1, 0}, { 0, 0, 1} },
            { { 0, 1, 0}, {-1, 0, 0}, { 0, 0, 1} },
            { { 0,-1, 0}, { 1, 0, 0}, { 0, 0, 1} },
            { { 0, 0, 1}, { 1, 0, 0}, { 0, 1, 0} },
            { { 0, 0,-1}, { 1, 0, 0}, { 0,-1, 0} },
        };
        for (const auto& F : Faces)
        {
            const uint32 Base = static_cast<uint32>(LOD.Vertices.size());
            const FVector FC = Center + FVector(F.N.X * Half.X, F.N.Y * Half.Y, F.N.Z * Half.Z);
            const FVector DU(F.U.X * Half.X, F.U.Y * Half.Y, F.U.Z * Half.Z);
            const FVector DV(F.V.X * Half.X, F.V.Y * Half.Y, F.V.Z * Half.Z);
            LOD.Vertices.push_back(MakeVert(FC - DU - DV, F.N, 0.0f, 0.0f));
            LOD.Vertices.push_back(MakeVert(FC + DU - DV, F.N, 1.0f, 0.0f));
            LOD.Vertices.push_back(MakeVert(FC + DU + DV, F.N, 1.0f, 1.0f));
            LOD.Vertices.push_back(MakeVert(FC - DU + DV, F.N, 0.0f, 1.0f));
            AppendTri(LOD, Base + 0, Base + 1, Base + 2);
            AppendTri(LOD, Base + 0, Base + 2, Base + 3);
        }
    }

    void AppendCylinderGeometry(
        FStaticMeshLOD& LOD,
        const FVector& Center,
        float RadiusTop,
        float RadiusBottom,
        float Height,
        uint32 Segments)
    {
        Segments = std::max(3u, Segments);
        const float HalfH = Height * 0.5f;
        const float SlopeZ = (RadiusBottom - RadiusTop) / std::max(1e-3f, Height);

        // Side wall
        const uint32 SideBase = static_cast<uint32>(LOD.Vertices.size());
        for (uint32 i = 0; i <= Segments; ++i)
        {
            const float U = static_cast<float>(i) / static_cast<float>(Segments);
            const float Ang = U * 2.0f * GPi;
            const float Ca = std::cos(Ang);
            const float Sa = std::sin(Ang);
            const FVector N = FVector(Ca, Sa, SlopeZ).GetSafeNormal();
            LOD.Vertices.push_back(MakeVert(Center + FVector(Ca * RadiusBottom, Sa * RadiusBottom, -HalfH), N, U, 0.0f));
            LOD.Vertices.push_back(MakeVert(Center + FVector(Ca * RadiusTop, Sa * RadiusTop, HalfH), N, U, 1.0f));
        }
        for (uint32 i = 0; i < Segments; ++i)
        {
            const uint32 A = SideBase + i * 2;
            AppendTri(LOD, A, A + 2, A + 3);
            AppendTri(LOD, A, A + 3, A + 1);
        }

        // Top cap
        if (RadiusTop > 1e-3f)
        {
            const uint32 CenterIdx = static_cast<uint32>(LOD.Vertices.size());
            LOD.Vertices.push_back(MakeVert(Center + FVector(0, 0, HalfH), FVector(0, 0, 1), 0.5f, 0.5f));
            for (uint32 i = 0; i <= Segments; ++i)
            {
                const float Ang = (static_cast<float>(i) / static_cast<float>(Segments)) * 2.0f * GPi;
                const float Ca = std::cos(Ang);
                const float Sa = std::sin(Ang);
                LOD.Vertices.push_back(MakeVert(Center + FVector(Ca * RadiusTop, Sa * RadiusTop, HalfH), FVector(0, 0, 1), 0.5f + 0.5f * Ca, 0.5f + 0.5f * Sa));
            }
            for (uint32 i = 0; i < Segments; ++i)
            {
                AppendTri(LOD, CenterIdx, CenterIdx + 1 + i, CenterIdx + 2 + i);
            }
        }

        // Bottom cap
        if (RadiusBottom > 1e-3f)
        {
            const uint32 CenterIdx = static_cast<uint32>(LOD.Vertices.size());
            LOD.Vertices.push_back(MakeVert(Center + FVector(0, 0, -HalfH), FVector(0, 0, -1), 0.5f, 0.5f));
            for (uint32 i = 0; i <= Segments; ++i)
            {
                const float Ang = (static_cast<float>(i) / static_cast<float>(Segments)) * 2.0f * GPi;
                const float Ca = std::cos(Ang);
                const float Sa = std::sin(Ang);
                LOD.Vertices.push_back(MakeVert(Center + FVector(Ca * RadiusBottom, Sa * RadiusBottom, -HalfH), FVector(0, 0, -1), 0.5f + 0.5f * Ca, 0.5f - 0.5f * Sa));
            }
            for (uint32 i = 0; i < Segments; ++i)
            {
                AppendTri(LOD, CenterIdx, CenterIdx + 2 + i, CenterIdx + 1 + i);
            }
        }
    }

    void AppendSphereGeometry(FStaticMeshLOD& LOD, const FVector& Center, float Radius, uint32 Slices, uint32 Stacks)
    {
        Slices = std::max(6u, Slices);
        Stacks = std::max(4u, Stacks);
        const uint32 Base = static_cast<uint32>(LOD.Vertices.size());
        for (uint32 St = 0; St <= Stacks; ++St)
        {
            const float V = static_cast<float>(St) / static_cast<float>(Stacks);
            const float Phi = V * GPi;
            const float Sp = std::sin(Phi);
            const float Cp = std::cos(Phi);
            for (uint32 Sl = 0; Sl <= Slices; ++Sl)
            {
                const float U = static_cast<float>(Sl) / static_cast<float>(Slices);
                const float Theta = U * 2.0f * GPi;
                const FVector N(Sp * std::cos(Theta), Sp * std::sin(Theta), Cp);
                LOD.Vertices.push_back(MakeVert(Center + N * Radius, N, U, V));
            }
        }
        const uint32 Stride = Slices + 1;
        for (uint32 St = 0; St < Stacks; ++St)
        {
            for (uint32 Sl = 0; Sl < Slices; ++Sl)
            {
                const uint32 A = Base + St * Stride + Sl;
                const uint32 B = A + Stride;
                AppendTri(LOD, A, B, B + 1);
                AppendTri(LOD, A, B + 1, A + 1);
            }
        }
    }

    TSharedPtr<UStaticMesh> FinalizeMesh(FStaticMeshLOD&& LOD, TArray<FMaterialAssetData>&& Materials, const FString& Name)
    {
        auto Mesh = std::make_shared<UStaticMesh>();
        Mesh->Name = Name;
        Mesh->SourcePath = "Procedural://" + Name;
        if (LOD.Sections.empty())
        {
            FStaticMeshSection Sec;
            Sec.MaterialIndex = 0;
            Sec.FirstIndex = 0;
            Sec.IndexCount = static_cast<uint32>(LOD.Indices.size());
            LOD.Sections.push_back(Sec);
        }
        FMeshProcessor::OptimizeLOD(LOD, nullptr);
        FMeshProcessor::BuildMeshlets(LOD, nullptr);
        Mesh->RenderData.LocalBounds = FMeshProcessor::ComputeBounds(LOD);
        Mesh->RenderData.LODs.push_back(std::move(LOD));
        Mesh->RenderData.Materials = std::move(Materials);
        return Mesh;
    }
}

TSharedPtr<UStaticMesh> FProceduralMeshBuilder::CreateBox(
    const FVector& HalfExtents, const FMaterialAssetData& Material, const FString& DebugName)
{
    FStaticMeshLOD LOD;
    AppendBoxGeometry(LOD, FVector::ZeroVector(), HalfExtents);
    return FinalizeMesh(std::move(LOD), { Material }, DebugName);
}

TSharedPtr<UStaticMesh> FProceduralMeshBuilder::CreateCylinder(
    float RadiusTop, float RadiusBottom, float Height, uint32 Segments,
    const FMaterialAssetData& Material, const FString& DebugName)
{
    FStaticMeshLOD LOD;
    AppendCylinderGeometry(LOD, FVector::ZeroVector(), RadiusTop, RadiusBottom, Height, Segments);
    return FinalizeMesh(std::move(LOD), { Material }, DebugName);
}

TSharedPtr<UStaticMesh> FProceduralMeshBuilder::CreateRing(
    float InnerRadius, float OuterRadius, float Height, uint32 Segments,
    const FMaterialAssetData& Material, const FString& DebugName)
{
    Segments = std::max(8u, Segments);
    const float HalfH = Height * 0.5f;
    FStaticMeshLOD LOD;

    auto AddStrip = [&](float ZVal, bool bTop) {
        const uint32 Base = static_cast<uint32>(LOD.Vertices.size());
        const FVector N(0, 0, bTop ? 1.0f : -1.0f);
        for (uint32 i = 0; i <= Segments; ++i)
        {
            const float U = static_cast<float>(i) / static_cast<float>(Segments);
            const float Ang = U * 2.0f * GPi;
            const float Ca = std::cos(Ang);
            const float Sa = std::sin(Ang);
            LOD.Vertices.push_back(MakeVert(FVector(Ca * InnerRadius, Sa * InnerRadius, ZVal), N, U, 0.0f));
            LOD.Vertices.push_back(MakeVert(FVector(Ca * OuterRadius, Sa * OuterRadius, ZVal), N, U, 1.0f));
        }
        for (uint32 i = 0; i < Segments; ++i)
        {
            const uint32 A = Base + i * 2;
            if (bTop)
            {
                AppendTri(LOD, A, A + 1, A + 3);
                AppendTri(LOD, A, A + 3, A + 2);
            }
            else
            {
                AppendTri(LOD, A, A + 3, A + 1);
                AppendTri(LOD, A, A + 2, A + 3);
            }
        }
    };
    AddStrip(HalfH, true);
    AddStrip(-HalfH, false);

    // Outer & Inner walls
    auto AddWall = [&](float R, bool bOutward) {
        const uint32 Base = static_cast<uint32>(LOD.Vertices.size());
        const float Sign = bOutward ? 1.0f : -1.0f;
        for (uint32 i = 0; i <= Segments; ++i)
        {
            const float U = static_cast<float>(i) / static_cast<float>(Segments);
            const float Ang = U * 2.0f * GPi;
            const float Ca = std::cos(Ang);
            const float Sa = std::sin(Ang);
            const FVector N(Ca * Sign, Sa * Sign, 0.0f);
            LOD.Vertices.push_back(MakeVert(FVector(Ca * R, Sa * R, -HalfH), N, U, 0.0f));
            LOD.Vertices.push_back(MakeVert(FVector(Ca * R, Sa * R, HalfH), N, U, 1.0f));
        }
        for (uint32 i = 0; i < Segments; ++i)
        {
            const uint32 A = Base + i * 2;
            if (bOutward)
            {
                AppendTri(LOD, A, A + 2, A + 3);
                AppendTri(LOD, A, A + 3, A + 1);
            }
            else
            {
                AppendTri(LOD, A, A + 3, A + 2);
                AppendTri(LOD, A, A + 1, A + 3);
            }
        }
    };
    AddWall(OuterRadius, true);
    AddWall(InnerRadius, false);

    return FinalizeMesh(std::move(LOD), { Material }, DebugName);
}

TSharedPtr<UStaticMesh> FProceduralMeshBuilder::CreateOctagonalPlatform(
    float Radius, float Thickness, const FMaterialAssetData& Material, const FString& DebugName)
{
    return CreateCylinder(Radius, Radius * 1.04f, Thickness, 8, Material, DebugName);
}

TSharedPtr<UStaticMesh> FProceduralMeshBuilder::CreateSphere(
    float Radius, uint32 Slices, uint32 Stacks,
    const FMaterialAssetData& Material, const FString& DebugName)
{
    FStaticMeshLOD LOD;
    AppendSphereGeometry(LOD, FVector::ZeroVector(), Radius, Slices, Stacks);
    return FinalizeMesh(std::move(LOD), { Material }, DebugName);
}

TSharedPtr<UStaticMesh> FProceduralMeshBuilder::CreateCapsule(
    float Radius, float HalfHeight, uint32 Segments,
    const FMaterialAssetData& Material, const FString& DebugName)
{
    FStaticMeshLOD LOD;
    AppendCylinderGeometry(LOD, FVector::ZeroVector(), Radius, Radius, HalfHeight * 2.0f, Segments);
    AppendSphereGeometry(LOD, FVector(0, 0, HalfHeight), Radius, Segments, 8);
    AppendSphereGeometry(LOD, FVector(0, 0, -HalfHeight), Radius, Segments, 8);
    return FinalizeMesh(std::move(LOD), { Material }, DebugName);
}

TSharedPtr<UStaticMesh> FProceduralMeshBuilder::CreateStylizedFighter(
    const FVector& PrimaryColor, const FVector& AccentColor, bool bIsBoss, const FString& DebugName)
{
    const float S = bIsBoss ? 2.60f : 1.90f; // Hero-scale silhouette (~300cm / ~440cm) clearly readable in 4-tier arena
    FMaterialAssetData PrimaryMat;
    PrimaryMat.Name = DebugName + "_Primary";
    PrimaryMat.BaseColor[0] = PrimaryColor.X;
    PrimaryMat.BaseColor[1] = PrimaryColor.Y;
    PrimaryMat.BaseColor[2] = PrimaryColor.Z;
    PrimaryMat.Metallic = 0.45f;
    PrimaryMat.Roughness = 0.30f;
    PrimaryMat.EmissiveColor[0] = PrimaryColor.X * 0.25f;
    PrimaryMat.EmissiveColor[1] = PrimaryColor.Y * 0.25f;
    PrimaryMat.EmissiveColor[2] = PrimaryColor.Z * 0.25f;

    FMaterialAssetData AccentMat;
    AccentMat.Name = DebugName + "_Accent";
    AccentMat.BaseColor[0] = AccentColor.X;
    AccentMat.BaseColor[1] = AccentColor.Y;
    AccentMat.BaseColor[2] = AccentColor.Z;
    AccentMat.Metallic = 0.85f;
    AccentMat.Roughness = 0.20f;
    AccentMat.EmissiveColor[0] = AccentColor.X * 2.2f;
    AccentMat.EmissiveColor[1] = AccentColor.Y * 2.2f;
    AccentMat.EmissiveColor[2] = AccentColor.Z * 2.2f;

    FStaticMeshLOD LOD;
    // Section 0: Primary body (boots, armored skirt, torso, wide shoulders, head, cape)
    const uint32 Sec0Start = static_cast<uint32>(LOD.Indices.size());
    AppendCylinderGeometry(LOD, FVector(0, 0, 26 * S), 28 * S, 42 * S, 52 * S, 14); // Base/greaves
    AppendCylinderGeometry(LOD, FVector(0, 0, 88 * S), 34 * S, 24 * S, 78 * S, 14); // Armored torso
    AppendBoxGeometry(LOD, FVector(0, -39 * S, 118 * S), FVector(16 * S, 18 * S, 16 * S)); // Left pauldron
    AppendBoxGeometry(LOD, FVector(0,  39 * S, 118 * S), FVector(16 * S, 18 * S, 16 * S)); // Right pauldron
    AppendBoxGeometry(LOD, FVector(-20 * S, 0, 74 * S), FVector(5 * S, 28 * S, 42 * S));   // Flowing cape
    AppendSphereGeometry(LOD, FVector(0, 0, 146 * S), 22 * S, 14, 10); // Helmet/head
    FStaticMeshSection Sec0{ 0u, Sec0Start, static_cast<uint32>(LOD.Indices.size()) - Sec0Start };
    LOD.Sections.push_back(Sec0);

    // Section 1: High-contrast glowing crest, chest core, halo wings & weapon blade
    const uint32 Sec1Start = static_cast<uint32>(LOD.Indices.size());
    AppendSphereGeometry(LOD, FVector(24 * S, 0, 96 * S), 10 * S, 10, 8); // Chest core
    AppendBoxGeometry(LOD, FVector(19 * S, 0, 148 * S), FVector(6 * S, 15 * S, 5 * S)); // Glowing visor
    AppendBoxGeometry(LOD, FVector(34 * S, 44 * S, 96 * S), FVector(58 * S, 4.5f * S, 7.0f * S)); // Weapon blade
    AppendBoxGeometry(LOD, FVector(-14 * S, 0, 168 * S), FVector(5 * S, 22 * S, 12 * S)); // Crown crest
    if (bIsBoss)
    {
        AppendBoxGeometry(LOD, FVector(-24 * S, -76 * S, 128 * S), FVector(8 * S, 52 * S, 36 * S));
        AppendBoxGeometry(LOD, FVector(-24 * S,  76 * S, 128 * S), FVector(8 * S, 52 * S, 36 * S));
    }
    else
    {
        // Stylized back light-fins so characters pop clearly from every camera angle
        AppendBoxGeometry(LOD, FVector(-24 * S, -32 * S, 118 * S), FVector(4 * S, 16 * S, 24 * S));
        AppendBoxGeometry(LOD, FVector(-24 * S,  32 * S, 118 * S), FVector(4 * S, 16 * S, 24 * S));
    }
    FStaticMeshSection Sec1{ 1u, Sec1Start, static_cast<uint32>(LOD.Indices.size()) - Sec1Start };
    LOD.Sections.push_back(Sec1);

    return FinalizeMesh(std::move(LOD), { PrimaryMat, AccentMat }, DebugName);
}
