#pragma once

#include "EditorPanels.h"
#include "EditorUiStyle.h"
#include "EditorUiWidgets.h"
#include "AssetImporter.h"
#include "DynamicRHI.h"
#include "Localization/LocalizationManager.h"

#include <imgui.h>
#include <cstdio>
#include <cstring>
#include <cctype>
#include <algorithm>
#include <cmath>
#include <limits>

namespace
{
    FString ToLowerAscii(const FString& S)
    {
        FString Out = S;
        for (char& C : Out)
        {
            C = static_cast<char>(std::tolower(static_cast<unsigned char>(C)));
        }
        return Out;
    }

    const char* NodeTypeBadge(ESceneNodeType T)
    {
        switch (T)
        {
        case ESceneNodeType::Folder:           return "[组]";
        case ESceneNodeType::Camera:           return "[机]";
        case ESceneNodeType::DirectionalLight: return "[日]";
        case ESceneNodeType::PointLight:       return "[灯]";
        case ESceneNodeType::StaticMesh:       return "[模]";
        case ESceneNodeType::PostProcessAndGI: return "[环]";
        case ESceneNodeType::SkyAtmosphere:    return "[云]";
        case ESceneNodeType::ParticleEmitter:  return "[粒]";
        case ESceneNodeType::Billboard:        return "[牌]";
        case ESceneNodeType::Decal:            return "[贴]";
        case ESceneNodeType::TranslucentMesh:  return "[透]";
        case ESceneNodeType::SkeletalMesh:     return "[骨]";
        case ESceneNodeType::Vegetation:       return "[植]";
        default:                               return "[点]";
        }
    }

    ImU32 NodeTypeColor(ESceneNodeType T)
    {
        switch (T)
        {
        case ESceneNodeType::DirectionalLight: return IM_COL32(255, 220, 120, 255);
        case ESceneNodeType::PointLight:       return IM_COL32(255, 175, 95, 255);
        case ESceneNodeType::Camera:           return IM_COL32(130, 210, 255, 255);
        case ESceneNodeType::StaticMesh:       return IM_COL32(165, 230, 165, 255);
        case ESceneNodeType::PostProcessAndGI: return IM_COL32(195, 155, 255, 255);
        case ESceneNodeType::SkyAtmosphere:    return IM_COL32(120, 198, 255, 255);
        case ESceneNodeType::ParticleEmitter:  return IM_COL32(255, 155, 88, 255);
        case ESceneNodeType::Billboard:        return IM_COL32(95, 235, 210, 255);
        case ESceneNodeType::Decal:            return IM_COL32(226, 128, 210, 255);
        case ESceneNodeType::TranslucentMesh:  return IM_COL32(98, 212, 235, 255);
        case ESceneNodeType::SkeletalMesh:     return IM_COL32(238, 128, 118, 255);
        case ESceneNodeType::Vegetation:       return IM_COL32(110, 218, 122, 255);
        default:                               return IM_COL32(195, 202, 215, 255);
        }
    }

    const char* NodeTypeFullName(ESceneNodeType T)
    {
        switch (T)
        {
        case ESceneNodeType::Folder:           return "分组节点 (Folder)";
        case ESceneNodeType::Camera:           return "摄像机 (Camera)";
        case ESceneNodeType::DirectionalLight: return "方向光 (DirectionalLight)";
        case ESceneNodeType::PointLight:       return "点光源 (PointLight)";
        case ESceneNodeType::StaticMesh:       return "静态网格体 (StaticMesh)";
        case ESceneNodeType::PostProcessAndGI: return "渲染环境与 GI";
        case ESceneNodeType::SkyAtmosphere:    return "大气与体积云 (SkyAtmosphere)";
        case ESceneNodeType::ParticleEmitter:  return "粒子发射器 (ParticleEmitter)";
        case ESceneNodeType::Billboard:        return "公告牌 (Billboard)";
        case ESceneNodeType::Decal:            return "延迟贴花 (Decal)";
        case ESceneNodeType::TranslucentMesh:  return "半透明物体 (TranslucentMesh)";
        case ESceneNodeType::SkeletalMesh:     return "骨骼角色 (SkeletalMesh)";
        case ESceneNodeType::Vegetation:       return "植被簇 (Vegetation)";
        default:                               return "场景节点";
        }
    }

    bool ProjectWorldToScreen(
        const FVector& WorldPos,
        const FMatrix& ViewProj,
        const ImVec2& ImgPos,
        const ImVec2& ImgSize,
        ImVec2& OutScreen)
    {
        const FVector4 Clip = ViewProj.TransformFVector4(FVector4(WorldPos, 1.0f));
        if (Clip.W <= 1e-4f)
        {
            return false;
        }
        const float NdcX = Clip.X / Clip.W;
        const float NdcY = Clip.Y / Clip.W;
        OutScreen.x = ImgPos.x + (NdcX * 0.5f + 0.5f) * ImgSize.x;
        OutScreen.y = ImgPos.y + (NdcY * 0.5f + 0.5f) * ImgSize.y;
        return true;
    }

    void ScreenToWorldRay(
        const ImVec2& MousePos,
        const ImVec2& ImgPos,
        const ImVec2& ImgSize,
        const FMatrix& InvViewProj,
        FVector& OutOrigin,
        FVector& OutDir)
    {
        const float UVx = (MousePos.x - ImgPos.x) / std::max(ImgSize.x, 1.0f);
        const float UVy = (MousePos.y - ImgPos.y) / std::max(ImgSize.y, 1.0f);
        const float NdcX = UVx * 2.0f - 1.0f;
        const float NdcY = UVy * 2.0f - 1.0f;
        // Vulkan Reversed-Z: near plane is z = 1.0, mid plane is z = 0.5
        const FVector4 PN = InvViewProj.TransformFVector4(FVector4(NdcX, NdcY, 1.0f, 1.0f));
        const FVector4 PM = InvViewProj.TransformFVector4(FVector4(NdcX, NdcY, 0.5f, 1.0f));
        OutOrigin = FVector(PN.X, PN.Y, PN.Z) * (1.0f / std::max(std::abs(PN.W), 1e-6f));
        const FVector Mid = FVector(PM.X, PM.Y, PM.Z) * (1.0f / std::max(std::abs(PM.W), 1e-6f));
        OutDir = (Mid - OutOrigin).GetSafeNormal();
    }

    float ClosestParamOnAxisToRay(
        const FVector& AxisOrigin,
        const FVector& AxisDir,
        const FVector& RayOrigin,
        const FVector& RayDir)
    {
        const FVector W0 = AxisOrigin - RayOrigin;
        const float A = FVector::DotProduct(AxisDir, AxisDir);
        const float B = FVector::DotProduct(AxisDir, RayDir);
        const float C = FVector::DotProduct(RayDir, RayDir);
        const float D = FVector::DotProduct(AxisDir, W0);
        const float E = FVector::DotProduct(RayDir, W0);
        const float Denom = A * C - B * B;
        if (std::abs(Denom) < 1e-5f) return 0.0f;
        return (B * E - C * D) / Denom;
    }

    bool IntersectRayPlane(
        const FVector& RayOrigin,
        const FVector& RayDir,
        const FVector& PlanePoint,
        const FVector& PlaneNormal,
        FVector& OutHit)
    {
        const float Denom = FVector::DotProduct(RayDir, PlaneNormal);
        if (std::abs(Denom) < 1e-5f) return false;
        const float T = FVector::DotProduct(PlanePoint - RayOrigin, PlaneNormal) / Denom;
        if (T < 0.0f) return false;
        OutHit = RayOrigin + RayDir * T;
        return true;
    }

    float DistancePointToSegment(const ImVec2& P, const ImVec2& A, const ImVec2& B)
    {
        const float Vx = B.x - A.x;
        const float Vy = B.y - A.y;
        const float Wx = P.x - A.x;
        const float Wy = P.y - A.y;
        const float LenSq = Vx * Vx + Vy * Vy;
        const float T = (LenSq > 1e-4f) ? std::clamp((Wx * Vx + Wy * Vy) / LenSq, 0.0f, 1.0f) : 0.0f;
        const float Dx = P.x - (A.x + Vx * T);
        const float Dy = P.y - (A.y + Vy * T);
        return std::sqrt(Dx * Dx + Dy * Dy);
    }

    bool PointInQuad(const ImVec2& P, const ImVec2& A, const ImVec2& B, const ImVec2& C, const ImVec2& D)
    {
        auto Cross = [](const ImVec2& O, const ImVec2& U, const ImVec2& V) {
            return (U.x - O.x) * (V.y - O.y) - (U.y - O.y) * (V.x - O.x);
        };
        const float C0 = Cross(A, B, P);
        const float C1 = Cross(B, C, P);
        const float C2 = Cross(C, D, P);
        const float C3 = Cross(D, A, P);
        const bool AllPos = (C0 >= 0 && C1 >= 0 && C2 >= 0 && C3 >= 0);
        const bool AllNeg = (C0 <= 0 && C1 <= 0 && C2 <= 0 && C3 <= 0);
        return AllPos || AllNeg;
    }

    FVector WorldPosOfNode(const FSceneNode& N)
    {
        return FVector(N.WorldMatrix.M[3][0], N.WorldMatrix.M[3][1], N.WorldMatrix.M[3][2]);
    }
}
