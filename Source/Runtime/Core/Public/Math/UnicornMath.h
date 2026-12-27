#pragma once

#include "CoreMinimal.h"
#include <glm/glm.hpp>
#include <glm/gtc/quaternion.hpp>
#include <glm/gtc/matrix_transform.hpp>
#include <cmath>

// ============================================================================
// UnicornEngine Math Library (UE-aligned)
// Coordinate System: Left-Handed, Z-Up (+X Forward, +Y Right, +Z Up)
// Unit: 1.0f = 1 cm
// ============================================================================

constexpr float UNICORN_PI = 3.14159265358979323846f;
constexpr float UNICORN_SMALL_NUMBER = 1.e-6f;

inline float DegreesToRadians(float Deg) { return Deg * (UNICORN_PI / 180.0f); }
inline float RadiansToDegrees(float Rad) { return Rad * (180.0f / UNICORN_PI); }

struct FIntPoint
{
    int32 X = 0;
    int32 Y = 0;

    constexpr FIntPoint() = default;
    constexpr FIntPoint(int32 InX, int32 InY) : X(InX), Y(InY) {}
    constexpr bool operator==(const FIntPoint& Other) const = default;
};

struct FVector2D
{
    float X = 0.0f;
    float Y = 0.0f;

    constexpr FVector2D() = default;
    constexpr FVector2D(float InX, float InY) : X(InX), Y(InY) {}
};

struct FVector
{
    float X = 0.0f;
    float Y = 0.0f;
    float Z = 0.0f;

    constexpr FVector() = default;
    constexpr FVector(float InX, float InY, float InZ) : X(InX), Y(InY), Z(InZ) {}
    explicit constexpr FVector(float S) : X(S), Y(S), Z(S) {}

    static constexpr FVector ZeroVector()    { return FVector(0.0f, 0.0f, 0.0f); }
    static constexpr FVector OneVector()     { return FVector(1.0f, 1.0f, 1.0f); }
    static constexpr FVector ForwardVector() { return FVector(1.0f, 0.0f, 0.0f); } // +X
    static constexpr FVector RightVector()   { return FVector(0.0f, 1.0f, 0.0f); } // +Y
    static constexpr FVector UpVector()      { return FVector(0.0f, 0.0f, 1.0f); } // +Z

    glm::vec3 ToGLM() const { return glm::vec3(X, Y, Z); }
    static FVector FromGLM(const glm::vec3& V) { return FVector(V.x, V.y, V.z); }

    FVector operator+(const FVector& O) const { return FVector(X + O.X, Y + O.Y, Z + O.Z); }
    FVector operator-(const FVector& O) const { return FVector(X - O.X, Y - O.Y, Z - O.Z); }
    FVector operator*(float S) const { return FVector(X * S, Y * S, Z * S); }
    FVector operator-() const { return FVector(-X, -Y, -Z); }

    float SizeSquared() const { return X * X + Y * Y + Z * Z; }
    float Size() const { return std::sqrt(SizeSquared()); }

    FVector GetSafeNormal() const
    {
        const float Len = Size();
        return (Len > UNICORN_SMALL_NUMBER) ? FVector(X / Len, Y / Len, Z / Len) : ZeroVector();
    }

    static float DotProduct(const FVector& A, const FVector& B)
    {
        return A.X * B.X + A.Y * B.Y + A.Z * B.Z;
    }

    // Left-handed cross product: +X x +Y = +Z (thumb up when curling X->Y in LH frame? In LH, XxY = -Z by RH rule;
    // keep standard vector algebra (Ay*Bz - Az*By, Az*Bx - Ax*Bz, Ax*By - Ay*Bx) matching GLM & UE convention.)
    static FVector CrossProduct(const FVector& A, const FVector& B)
    {
        return FVector(
            A.Y * B.Z - A.Z * B.Y,
            A.Z * B.X - A.X * B.Z,
            A.X * B.Y - A.Y * B.X
        );
    }
};

struct FVector4
{
    float X = 0.0f;
    float Y = 0.0f;
    float Z = 0.0f;
    float W = 0.0f;

    constexpr FVector4() = default;
    constexpr FVector4(float InX, float InY, float InZ, float InW) : X(InX), Y(InY), Z(InZ), W(InW) {}
    constexpr FVector4(const FVector& V, float InW) : X(V.X), Y(V.Y), Z(V.Z), W(InW) {}
    glm::vec4 ToGLM() const { return glm::vec4(X, Y, Z, W); }
    static FVector4 FromGLM(const glm::vec4& V) { return FVector4(V.x, V.y, V.z, V.w); }
};

struct FQuat
{
    float X = 0.0f;
    float Y = 0.0f;
    float Z = 0.0f;
    float W = 1.0f;

    constexpr FQuat() = default;
    constexpr FQuat(float InX, float InY, float InZ, float InW) : X(InX), Y(InY), Z(InZ), W(InW) {}

    static FQuat Identity() { return FQuat(0.0f, 0.0f, 0.0f, 1.0f); }
    static FQuat FromAxisAngle(const FVector& Axis, float AngleRadians)
    {
        const glm::quat Q = glm::angleAxis(AngleRadians, Axis.GetSafeNormal().ToGLM());
        return FQuat(Q.x, Q.y, Q.z, Q.w);
    }
    glm::quat ToGLM() const { return glm::quat(W, X, Y, Z); }
};

struct FRotator
{
    float Pitch = 0.0f; // Around Y (Right) in degrees
    float Yaw   = 0.0f; // Around Z (Up) in degrees
    float Roll  = 0.0f; // Around X (Forward) in degrees

    constexpr FRotator() = default;
    constexpr FRotator(float InPitch, float InYaw, float InRoll)
        : Pitch(InPitch), Yaw(InYaw), Roll(InRoll)
    {
    }

    FQuat ToQuat() const
    {
        const glm::quat QZ = glm::angleAxis(DegreesToRadians(Yaw),   glm::vec3(0.0f, 0.0f, 1.0f));
        const glm::quat QY = glm::angleAxis(DegreesToRadians(Pitch), glm::vec3(0.0f, 1.0f, 0.0f));
        const glm::quat QX = glm::angleAxis(DegreesToRadians(Roll),  glm::vec3(1.0f, 0.0f, 0.0f));
        const glm::quat Q = QZ * QY * QX;
        return FQuat(Q.x, Q.y, Q.z, Q.w);
    }
};

// Column-major 4x4 matrix matching GLM / HLSL-SPIR-V conventions
struct FMatrix
{
    glm::mat4 M{ 1.0f };

    FMatrix() = default;
    explicit FMatrix(const glm::mat4& InM) : M(InM) {}

    static FMatrix Identity() { return FMatrix(glm::mat4(1.0f)); }

    FMatrix operator*(const FMatrix& Other) const { return FMatrix(M * Other.M); }
    FVector4 TransformFVector4(const FVector4& V) const { return FVector4::FromGLM(M * V.ToGLM()); }
    FVector TransformPosition(const FVector& P) const { return FVector::FromGLM(glm::vec3(M * glm::vec4(P.ToGLM(), 1.0f))); }
    FVector TransformVector(const FVector& V) const { return FVector::FromGLM(glm::vec3(M * glm::vec4(V.ToGLM(), 0.0f))); }

    FMatrix Transposed() const { return FMatrix(glm::transpose(M)); }
    FMatrix Inverted() const { return FMatrix(glm::inverse(M)); }
    const float* Data() const { return &M[0][0]; }

    static FMatrix Translation(const FVector& Pos)
    {
        return FMatrix(glm::translate(glm::mat4(1.0f), Pos.ToGLM()));
    }

    static FMatrix Scale(const FVector& S)
    {
        return FMatrix(glm::scale(glm::mat4(1.0f), S.ToGLM()));
    }

    static FMatrix Rotation(const FQuat& Q)
    {
        return FMatrix(glm::mat4_cast(Q.ToGLM()));
    }

    // Left-handed Z-Up LookAt mapped directly into Vulkan clip-friendly view space:
    // +X = Right, +Y = Up (flipped by PerspectiveReversedZ for Vulkan NDC), +Z = Forward depth (> 0)
    static FMatrix LookAtLH(const FVector& Eye, const FVector& Target, const FVector& Up = FVector::UpVector())
    {
        const FVector Forward = (Target - Eye).GetSafeNormal(); // +Z in view space
        // In LH Z-Up (+X fwd, +Y right, +Z up), Right = Up x Forward
        FVector Right = FVector::CrossProduct(Up, Forward).GetSafeNormal();
        if (Right.SizeSquared() < UNICORN_SMALL_NUMBER)
        {
            Right = FVector::RightVector();
        }
        const FVector TrueUp = FVector::CrossProduct(Forward, Right);

        glm::mat4 View(1.0f);
        View[0][0] = Right.X;   View[1][0] = Right.Y;   View[2][0] = Right.Z;   View[3][0] = -FVector::DotProduct(Right, Eye);
        View[0][1] = TrueUp.X;  View[1][1] = TrueUp.Y;  View[2][1] = TrueUp.Z;  View[3][1] = -FVector::DotProduct(TrueUp, Eye);
        View[0][2] = Forward.X; View[1][2] = Forward.Y; View[2][2] = Forward.Z; View[3][2] = -FVector::DotProduct(Forward, Eye);
        View[0][3] = 0.0f;      View[1][3] = 0.0f;      View[2][3] = 0.0f;      View[3][3] = 1.0f;
        return FMatrix(View);
    }

    // Infinite Reversed-Z Perspective Projection for Vulkan (NDC: X in [-1,1], Y flipped [-1,1] down, Z: Near=1.0, Far=0.0)
    static FMatrix PerspectiveReversedZ(float FovYRadians, float Aspect, float NearZ)
    {
        const float F = 1.0f / std::tan(FovYRadians * 0.5f);
        glm::mat4 Proj(0.0f);
        Proj[0][0] = F / Aspect;
        Proj[1][1] = -F;      // Vulkan Y-down clip space
        Proj[2][2] = 0.0f;    // Infinite far plane -> Z_ndc = 0.0
        Proj[2][3] = 1.0f;    // Left-handed: W_clip = +Z_view
        Proj[3][2] = NearZ;   // At Z_view = NearZ -> Z_ndc = NearZ / NearZ = 1.0
        return FMatrix(Proj);
    }

    // Reversed-Z Orthographic Projection for Vulkan (NDC: X in [-1,1], Y flipped [-1,1] down, Z: Near=1.0, Far=0.0)
    static FMatrix OrthoReversedZ(float Left, float Right, float Bottom, float Top, float NearZ, float FarZ)
    {
        glm::mat4 Proj(0.0f);
        Proj[0][0] = 2.0f / (Right - Left);
        Proj[3][0] = -(Right + Left) / (Right - Left);
        Proj[1][1] = -2.0f / (Top - Bottom); // Vulkan Y-down clip space
        Proj[3][1] = (Top + Bottom) / (Top - Bottom);
        Proj[2][2] = -1.0f / (FarZ - NearZ);
        Proj[3][2] = FarZ / (FarZ - NearZ);
        Proj[3][3] = 1.0f;
        return FMatrix(Proj);
    }
};

struct FTransform
{
    FQuat Rotation = FQuat::Identity();
    FVector Translation = FVector::ZeroVector();
    FVector Scale3D = FVector::OneVector();

    FMatrix ToMatrixWithScale() const
    {
        return FMatrix::Translation(Translation) * FMatrix::Rotation(Rotation) * FMatrix::Scale(Scale3D);
    }
};

struct FBox
{
    FVector Min = FVector::ZeroVector();
    FVector Max = FVector::ZeroVector();
    bool bIsValid = false;
};

struct FSphere
{
    FVector Center = FVector::ZeroVector();
    float Radius = 0.0f;
};
