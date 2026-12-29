#include "EditorPanels.h"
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

// ============================================================================
// SViewportPanel + Interactive 3D Transform Gizmo (UE LH Z-Up)
// ============================================================================
bool SViewportPanel::DrawAndInteractGizmo(
    UWorld& World,
    FSceneNode& Node,
    const FSceneView& View,
    float ImgX, float ImgY, float ImgW, float ImgH,
    bool bViewportHovered,
    bool bAllowInteract)
{
    if (Node.Type == ESceneNodeType::PostProcessAndGI || Node.Type == ESceneNodeType::SkyAtmosphere)
    {
        ActiveAxis = EGizmoAxis::None;
        HoveredAxis = EGizmoAxis::None;
        return false;
    }

    const ImVec2 ImgPos(ImgX, ImgY);
    const ImVec2 ImgSize(ImgW, ImgH);
    const ImVec2 MousePos = ImGui::GetIO().MousePos;
    ImDrawList* DL = ImGui::GetWindowDrawList();
    DL->PushClipRect(ImgPos, ImVec2(ImgPos.x + ImgSize.x, ImgPos.y + ImgSize.y), true);

    const FVector Origin = WorldPosOfNode(Node);
    const float CamDist = std::max(25.0f, (Origin - View.CameraPosition).Size());
    const float GizmoLen = std::max(10.0f, CamDist * 0.14f);

    // Visual helper for selected light node
    if (Node.Type == ESceneNodeType::PointLight)
    {
        ImVec2 LightPt;
        if (ProjectWorldToScreen(Origin, View.ViewProjMatrixUnjittered, ImgPos, ImgSize, LightPt))
        {
            const ImU32 LightCol = IM_COL32(
                static_cast<int>(std::clamp(Node.LightColor.X, 0.0f, 1.0f) * 255.0f),
                static_cast<int>(std::clamp(Node.LightColor.Y, 0.0f, 1.0f) * 255.0f),
                static_cast<int>(std::clamp(Node.LightColor.Z, 0.0f, 1.0f) * 255.0f),
                240);
            DL->AddCircleFilled(LightPt, 7.0f, LightCol);
            DL->AddCircle(LightPt, 11.0f, IM_COL32(255, 255, 255, 200), 16, 1.5f);
        }
        // Subtle radius circle on horizontal XY plane
        constexpr int Segs = 40;
        for (int i = 0; i < Segs; ++i)
        {
            const float A0 = (static_cast<float>(i) / Segs) * 2.0f * UNICORN_PI;
            const float A1 = (static_cast<float>(i + 1) / Segs) * 2.0f * UNICORN_PI;
            ImVec2 S0, S1;
            const FVector P0 = Origin + FVector(std::cos(A0) * Node.LightRadius, std::sin(A0) * Node.LightRadius, 0.0f);
            const FVector P1 = Origin + FVector(std::cos(A1) * Node.LightRadius, std::sin(A1) * Node.LightRadius, 0.0f);
            if (ProjectWorldToScreen(P0, View.ViewProjMatrixUnjittered, ImgPos, ImgSize, S0) &&
                ProjectWorldToScreen(P1, View.ViewProjMatrixUnjittered, ImgPos, ImgSize, S1))
            {
                DL->AddLine(S0, S1, IM_COL32(255, 210, 110, 95), 1.2f);
            }
        }
    }
    else if (Node.Type == ESceneNodeType::DirectionalLight)
    {
        const FVector Fwd = Node.WorldMatrix.TransformVector(FVector::ForwardVector()).GetSafeNormal();
        ImVec2 S0, S1;
        if (ProjectWorldToScreen(Origin, View.ViewProjMatrixUnjittered, ImgPos, ImgSize, S0) &&
            ProjectWorldToScreen(Origin + Fwd * (GizmoLen * 1.4f), View.ViewProjMatrixUnjittered, ImgPos, ImgSize, S1))
        {
            DL->AddLine(S0, S1, IM_COL32(255, 235, 110, 220), 2.5f);
            DL->AddCircleFilled(S1, 5.0f, IM_COL32(255, 235, 110, 255));
        }
    }
    else if (Node.Type == ESceneNodeType::ParticleEmitter)
    {
        const FVector Ext(
            Node.ParticleSpawnExtent.X * std::abs(Node.Transform.Scale.X),
            Node.ParticleSpawnExtent.Y * std::abs(Node.Transform.Scale.Y),
            Node.ParticleSpawnExtent.Z * std::abs(Node.Transform.Scale.Z));
        const FVector C[8] = {
            Origin + FVector(-Ext.X, -Ext.Y, -Ext.Z), Origin + FVector( Ext.X, -Ext.Y, -Ext.Z),
            Origin + FVector( Ext.X,  Ext.Y, -Ext.Z), Origin + FVector(-Ext.X,  Ext.Y, -Ext.Z),
            Origin + FVector(-Ext.X, -Ext.Y,  Ext.Z), Origin + FVector( Ext.X, -Ext.Y,  Ext.Z),
            Origin + FVector( Ext.X,  Ext.Y,  Ext.Z), Origin + FVector(-Ext.X,  Ext.Y,  Ext.Z)
        };
        static const int E[12][2] = {
            {0,1},{1,2},{2,3},{3,0},{4,5},{5,6},{6,7},{7,4},{0,4},{1,5},{2,6},{3,7}
        };
        for (int i = 0; i < 12; ++i)
        {
            ImVec2 P0, P1;
            if (ProjectWorldToScreen(C[E[i][0]], View.ViewProjMatrixUnjittered, ImgPos, ImgSize, P0) &&
                ProjectWorldToScreen(C[E[i][1]], View.ViewProjMatrixUnjittered, ImgPos, ImgSize, P1))
            {
                DL->AddLine(P0, P1, IM_COL32(255, 165, 92, 165), 1.3f);
            }
        }
    }
    else if (Node.Type == ESceneNodeType::Billboard)
    {
        ImVec2 BBPt;
        if (ProjectWorldToScreen(Origin, View.ViewProjMatrixUnjittered, ImgPos, ImgSize, BBPt))
        {
            constexpr float R = 13.0f;
            ImVec2 Pts[4] = {
                ImVec2(BBPt.x, BBPt.y - R), ImVec2(BBPt.x + R, BBPt.y),
                ImVec2(BBPt.x, BBPt.y + R), ImVec2(BBPt.x - R, BBPt.y)
            };
            DL->AddPolyline(Pts, 4, IM_COL32(95, 235, 210, 235), ImDrawFlags_Closed, 1.8f);
        }
    }
    else if (Node.Type == ESceneNodeType::Decal)
    {
        const FMatrix BoxWorld = Node.WorldMatrix * FMatrix::Scale(Node.DecalHalfExtents);
        const FVector LocalC[8] = {
            {-1,-1,-1},{ 1,-1,-1},{ 1, 1,-1},{-1, 1,-1},
            {-1,-1, 1},{ 1,-1, 1},{ 1, 1, 1},{-1, 1, 1}
        };
        static const int E[12][2] = {
            {0,1},{1,2},{2,3},{3,0},{4,5},{5,6},{6,7},{7,4},{0,4},{1,5},{2,6},{3,7}
        };
        for (int i = 0; i < 12; ++i)
        {
            ImVec2 P0, P1;
            if (ProjectWorldToScreen(BoxWorld.TransformPosition(LocalC[E[i][0]]), View.ViewProjMatrixUnjittered, ImgPos, ImgSize, P0) &&
                ProjectWorldToScreen(BoxWorld.TransformPosition(LocalC[E[i][1]]), View.ViewProjMatrixUnjittered, ImgPos, ImgSize, P1))
            {
                DL->AddLine(P0, P1, IM_COL32(226, 128, 210, 175), 1.4f);
            }
        }
    }

    ImVec2 OriginScr;
    if (!ProjectWorldToScreen(Origin, View.ViewProjMatrixUnjittered, ImgPos, ImgSize, OriginScr))
    {
        DL->PopClipRect();
        return ActiveAxis != EGizmoAxis::None;
    }

    static const FVector Axes[3] = {
        FVector(1.0f, 0.0f, 0.0f), // +X Forward (Red)
        FVector(0.0f, 1.0f, 0.0f), // +Y Right (Green)
        FVector(0.0f, 0.0f, 1.0f)  // +Z Up (Blue)
    };
    static const ImU32 BaseColors[3] = {
        IM_COL32(235, 78, 78, 255),
        IM_COL32(78, 215, 98, 255),
        IM_COL32(78, 152, 245, 255)
    };
    static const ImU32 HighlightCol = IM_COL32(255, 235, 75, 255);
    static const char* AxisNames[3] = { "X", "Y", "Z" };

    // Hit-test when not actively dragging
    if (ActiveAxis == EGizmoAxis::None)
    {
        HoveredAxis = EGizmoAxis::None;
        if (bAllowInteract && bViewportHovered)
        {
            float BestDist = 11.0f;
            if (GizmoMode == EGizmoMode::Translate || GizmoMode == EGizmoMode::Scale)
            {
                if (GizmoMode == EGizmoMode::Scale)
                {
                    const float Dc = std::hypot(MousePos.x - OriginScr.x, MousePos.y - OriginScr.y);
                    if (Dc < 12.0f)
                    {
                        HoveredAxis = EGizmoAxis::Uniform;
                        BestDist = Dc;
                    }
                }
                if (GizmoMode == EGizmoMode::Translate)
                {
                    const float P0 = GizmoLen * 0.28f;
                    const float P1 = GizmoLen * 0.56f;
                    const EGizmoAxis PlaneAxes[3] = { EGizmoAxis::XY, EGizmoAxis::XZ, EGizmoAxis::YZ };
                    const int PA[3] = { 0, 0, 1 };
                    const int PB[3] = { 1, 2, 2 };
                    for (int p = 0; p < 3; ++p)
                    {
                        ImVec2 Q0, Q1, Q2, Q3;
                        if (ProjectWorldToScreen(Origin + Axes[PA[p]] * P0 + Axes[PB[p]] * P0, View.ViewProjMatrixUnjittered, ImgPos, ImgSize, Q0) &&
                            ProjectWorldToScreen(Origin + Axes[PA[p]] * P1 + Axes[PB[p]] * P0, View.ViewProjMatrixUnjittered, ImgPos, ImgSize, Q1) &&
                            ProjectWorldToScreen(Origin + Axes[PA[p]] * P1 + Axes[PB[p]] * P1, View.ViewProjMatrixUnjittered, ImgPos, ImgSize, Q2) &&
                            ProjectWorldToScreen(Origin + Axes[PA[p]] * P0 + Axes[PB[p]] * P1, View.ViewProjMatrixUnjittered, ImgPos, ImgSize, Q3) &&
                            PointInQuad(MousePos, Q0, Q1, Q2, Q3))
                        {
                            HoveredAxis = PlaneAxes[p];
                            BestDist = 0.0f;
                        }
                    }
                }
                if (HoveredAxis == EGizmoAxis::None)
                {
                    const EGizmoAxis SingleAxes[3] = { EGizmoAxis::X, EGizmoAxis::Y, EGizmoAxis::Z };
                    for (int a = 0; a < 3; ++a)
                    {
                        ImVec2 Tip;
                        if (ProjectWorldToScreen(Origin + Axes[a] * GizmoLen, View.ViewProjMatrixUnjittered, ImgPos, ImgSize, Tip))
                        {
                            const float D = DistancePointToSegment(MousePos, OriginScr, Tip);
                            if (D < BestDist)
                            {
                                BestDist = D;
                                HoveredAxis = SingleAxes[a];
                            }
                        }
                    }
                }
            }
            else if (GizmoMode == EGizmoMode::Rotate)
            {
                const float RingR = GizmoLen * 0.88f;
                const EGizmoAxis RingAxes[3] = { EGizmoAxis::X, EGizmoAxis::Y, EGizmoAxis::Z };
                constexpr int Segs = 48;
                for (int a = 0; a < 3; ++a)
                {
                    const FVector U = Axes[(a + 1) % 3];
                    const FVector V = Axes[(a + 2) % 3];
                    for (int s = 0; s < Segs; ++s)
                    {
                        const float A0 = (static_cast<float>(s) / Segs) * 2.0f * UNICORN_PI;
                        const float A1 = (static_cast<float>(s + 1) / Segs) * 2.0f * UNICORN_PI;
                        ImVec2 P0, P1;
                        if (ProjectWorldToScreen(Origin + (U * std::cos(A0) + V * std::sin(A0)) * RingR, View.ViewProjMatrixUnjittered, ImgPos, ImgSize, P0) &&
                            ProjectWorldToScreen(Origin + (U * std::cos(A1) + V * std::sin(A1)) * RingR, View.ViewProjMatrixUnjittered, ImgPos, ImgSize, P1))
                        {
                            const float D = DistancePointToSegment(MousePos, P0, P1);
                            if (D < BestDist)
                            {
                                BestDist = D;
                                HoveredAxis = RingAxes[a];
                            }
                        }
                    }
                }
            }

            if (HoveredAxis != EGizmoAxis::None && ImGui::IsMouseClicked(ImGuiMouseButton_Left))
            {
                ActiveAxis = HoveredAxis;
                DragNodeId = Node.Id;
                DragStartWorldPos = Origin;
                DragStartTransform = Node.Transform;
                DragStartScreenX = MousePos.x;
                DragStartScreenY = MousePos.y;

                FVector RayO, RayD;
                ScreenToWorldRay(MousePos, ImgPos, ImgSize, View.InvViewProjMatrixUnjittered, RayO, RayD);
                if (GizmoMode == EGizmoMode::Translate)
                {
                    if (ActiveAxis == EGizmoAxis::X || ActiveAxis == EGizmoAxis::Y || ActiveAxis == EGizmoAxis::Z)
                    {
                        const int Idx = (ActiveAxis == EGizmoAxis::X) ? 0 : (ActiveAxis == EGizmoAxis::Y ? 1 : 2);
                        const float T = ClosestParamOnAxisToRay(Origin, Axes[Idx], RayO, RayD);
                        DragStartHitPoint = Origin + Axes[Idx] * T;
                    }
                    else
                    {
                        const FVector Normal = (ActiveAxis == EGizmoAxis::XY) ? Axes[2] : (ActiveAxis == EGizmoAxis::XZ ? Axes[1] : Axes[0]);
                        if (!IntersectRayPlane(RayO, RayD, Origin, Normal, DragStartHitPoint))
                            DragStartHitPoint = Origin;
                    }
                }
                else if (GizmoMode == EGizmoMode::Rotate)
                {
                    const int Idx = (ActiveAxis == EGizmoAxis::X) ? 0 : (ActiveAxis == EGizmoAxis::Y ? 1 : 2);
                    FVector Hit;
                    if (IntersectRayPlane(RayO, RayD, Origin, Axes[Idx], Hit))
                        DragStartDirOnPlane = (Hit - Origin).GetSafeNormal();
                    else
                        DragStartDirOnPlane = Axes[(Idx + 1) % 3];
                }
            }
        }
    }

    // Handle active drag
    if (ActiveAxis != EGizmoAxis::None)
    {
        if (!ImGui::IsMouseDown(ImGuiMouseButton_Left) || DragNodeId != Node.Id || !bAllowInteract)
        {
            ActiveAxis = EGizmoAxis::None;
        }
        else
        {
            FVector RayO, RayD;
            ScreenToWorldRay(MousePos, ImgPos, ImgSize, View.InvViewProjMatrixUnjittered, RayO, RayD);
            const FMatrix ParentInv = World.GetParentWorldMatrix(Node.Id).Inverted();

            if (GizmoMode == EGizmoMode::Translate)
            {
                FVector NewWorldPos = DragStartWorldPos;
                if (ActiveAxis == EGizmoAxis::X || ActiveAxis == EGizmoAxis::Y || ActiveAxis == EGizmoAxis::Z)
                {
                    const int Idx = (ActiveAxis == EGizmoAxis::X) ? 0 : (ActiveAxis == EGizmoAxis::Y ? 1 : 2);
                    const float T = ClosestParamOnAxisToRay(DragStartWorldPos, Axes[Idx], RayO, RayD);
                    const FVector Delta = (DragStartWorldPos + Axes[Idx] * T) - DragStartHitPoint;
                    NewWorldPos = DragStartWorldPos + Delta;
                }
                else
                {
                    const FVector Normal = (ActiveAxis == EGizmoAxis::XY) ? Axes[2] : (ActiveAxis == EGizmoAxis::XZ ? Axes[1] : Axes[0]);
                    FVector Hit;
                    if (IntersectRayPlane(RayO, RayD, DragStartWorldPos, Normal, Hit))
                    {
                        NewWorldPos = DragStartWorldPos + (Hit - DragStartHitPoint);
                    }
                }
                Node.Transform.Position = ParentInv.TransformPosition(NewWorldPos);
                if (Node.Type == ESceneNodeType::Camera)
                {
                    World.Camera.Position = NewWorldPos;
                }
            }
            else if (GizmoMode == EGizmoMode::Rotate)
            {
                const int Idx = (ActiveAxis == EGizmoAxis::X) ? 0 : (ActiveAxis == EGizmoAxis::Y ? 1 : 2);
                FVector Hit;
                if (IntersectRayPlane(RayO, RayD, DragStartWorldPos, Axes[Idx], Hit))
                {
                    const FVector CurrDir = (Hit - DragStartWorldPos).GetSafeNormal();
                    const float SinA = FVector::DotProduct(FVector::CrossProduct(DragStartDirOnPlane, CurrDir), Axes[Idx]);
                    const float CosA = FVector::DotProduct(DragStartDirOnPlane, CurrDir);
                    const float DeltaDeg = RadiansToDegrees(std::atan2(SinA, CosA));
                    if (Idx == 0)      Node.Transform.Rotation.Roll  = DragStartTransform.Rotation.Roll + DeltaDeg;
                    else if (Idx == 1) Node.Transform.Rotation.Pitch = std::clamp(DragStartTransform.Rotation.Pitch - DeltaDeg, -89.0f, 89.0f);
                    else               Node.Transform.Rotation.Yaw   = DragStartTransform.Rotation.Yaw + DeltaDeg;
                }
            }
            else if (GizmoMode == EGizmoMode::Scale)
            {
                if (ActiveAxis == EGizmoAxis::Uniform)
                {
                    const float DeltaPx = (MousePos.x - DragStartScreenX) - (MousePos.y - DragStartScreenY);
                    const float Factor = std::max(0.05f, 1.0f + DeltaPx * 0.008f);
                    Node.Transform.Scale = FVector(
                        std::max(0.01f, DragStartTransform.Scale.X * Factor),
                        std::max(0.01f, DragStartTransform.Scale.Y * Factor),
                        std::max(0.01f, DragStartTransform.Scale.Z * Factor));
                }
                else
                {
                    const int Idx = (ActiveAxis == EGizmoAxis::X) ? 0 : (ActiveAxis == EGizmoAxis::Y ? 1 : 2);
                    ImVec2 Tip;
                    float Factor = 1.0f;
                    if (ProjectWorldToScreen(Origin + Axes[Idx] * GizmoLen, View.ViewProjMatrixUnjittered, ImgPos, ImgSize, Tip))
                    {
                        const float Ax = Tip.x - OriginScr.x;
                        const float Ay = Tip.y - OriginScr.y;
                        const float Len = std::max(std::hypot(Ax, Ay), 1.0f);
                        const float Proj = ((MousePos.x - DragStartScreenX) * Ax + (MousePos.y - DragStartScreenY) * Ay) / Len;
                        Factor = std::max(0.05f, 1.0f + Proj / Len);
                    }
                    if (Idx == 0)      Node.Transform.Scale.X = std::max(0.01f, DragStartTransform.Scale.X * Factor);
                    else if (Idx == 1) Node.Transform.Scale.Y = std::max(0.01f, DragStartTransform.Scale.Y * Factor);
                    else               Node.Transform.Scale.Z = std::max(0.01f, DragStartTransform.Scale.Z * Factor);
                }
            }
        }
    }

    // Draw Gizmo geometry
    const EGizmoAxis LitAxis = (ActiveAxis != EGizmoAxis::None) ? ActiveAxis : HoveredAxis;
    if (GizmoMode == EGizmoMode::Translate || GizmoMode == EGizmoMode::Scale)
    {
        if (GizmoMode == EGizmoMode::Translate)
        {
            const float P0 = GizmoLen * 0.28f;
            const float P1 = GizmoLen * 0.56f;
            const EGizmoAxis PlaneAxes[3] = { EGizmoAxis::XY, EGizmoAxis::XZ, EGizmoAxis::YZ };
            const ImU32 PlaneCols[3] = {
                IM_COL32(78, 152, 245, 70),
                IM_COL32(78, 215, 98, 70),
                IM_COL32(235, 78, 78, 70)
            };
            const int PA[3] = { 0, 0, 1 };
            const int PB[3] = { 1, 2, 2 };
            for (int p = 0; p < 3; ++p)
            {
                ImVec2 Q0, Q1, Q2, Q3;
                if (ProjectWorldToScreen(Origin + Axes[PA[p]] * P0 + Axes[PB[p]] * P0, View.ViewProjMatrixUnjittered, ImgPos, ImgSize, Q0) &&
                    ProjectWorldToScreen(Origin + Axes[PA[p]] * P1 + Axes[PB[p]] * P0, View.ViewProjMatrixUnjittered, ImgPos, ImgSize, Q1) &&
                    ProjectWorldToScreen(Origin + Axes[PA[p]] * P1 + Axes[PB[p]] * P1, View.ViewProjMatrixUnjittered, ImgPos, ImgSize, Q2) &&
                    ProjectWorldToScreen(Origin + Axes[PA[p]] * P0 + Axes[PB[p]] * P1, View.ViewProjMatrixUnjittered, ImgPos, ImgSize, Q3))
                {
                    const bool bLit = (LitAxis == PlaneAxes[p]);
                    DL->AddQuadFilled(Q0, Q1, Q2, Q3, bLit ? IM_COL32(255, 235, 75, 130) : PlaneCols[p]);
                    DL->AddQuad(Q0, Q1, Q2, Q3, bLit ? HighlightCol : IM_COL32(220, 225, 235, 140), 1.2f);
                }
            }
        }

        const EGizmoAxis SingleAxes[3] = { EGizmoAxis::X, EGizmoAxis::Y, EGizmoAxis::Z };
        for (int a = 0; a < 3; ++a)
        {
            ImVec2 Tip;
            if (!ProjectWorldToScreen(Origin + Axes[a] * GizmoLen, View.ViewProjMatrixUnjittered, ImgPos, ImgSize, Tip)) continue;
            const bool bLit = (LitAxis == SingleAxes[a]);
            const ImU32 Col = bLit ? HighlightCol : BaseColors[a];
            DL->AddLine(OriginScr, Tip, Col, bLit ? 4.2f : 3.0f);

            const float Dx = Tip.x - OriginScr.x;
            const float Dy = Tip.y - OriginScr.y;
            const float Len = std::max(std::hypot(Dx, Dy), 1.0f);
            const float Ux = Dx / Len, Uy = Dy / Len;
            const float Px = -Uy, Py = Ux;

            if (GizmoMode == EGizmoMode::Translate)
            {
                const ImVec2 Base(Tip.x - Ux * 13.0f, Tip.y - Uy * 13.0f);
                DL->AddTriangleFilled(
                    Tip,
                    ImVec2(Base.x + Px * 5.5f, Base.y + Py * 5.5f),
                    ImVec2(Base.x - Px * 5.5f, Base.y - Py * 5.5f),
                    Col);
            }
            else
            {
                DL->AddRectFilled(ImVec2(Tip.x - 5.5f, Tip.y - 5.5f), ImVec2(Tip.x + 5.5f, Tip.y + 5.5f), Col);
            }
            DL->AddText(ImVec2(Tip.x + Ux * 8.0f - 4.0f, Tip.y + Uy * 8.0f - 7.0f), Col, AxisNames[a]);
        }

        if (GizmoMode == EGizmoMode::Scale)
        {
            const bool bLit = (LitAxis == EGizmoAxis::Uniform);
            DL->AddRectFilled(ImVec2(OriginScr.x - 6.0f, OriginScr.y - 6.0f), ImVec2(OriginScr.x + 6.0f, OriginScr.y + 6.0f),
                bLit ? HighlightCol : IM_COL32(235, 238, 245, 235));
        }
    }
    else if (GizmoMode == EGizmoMode::Rotate)
    {
        const float RingR = GizmoLen * 0.88f;
        const EGizmoAxis RingAxes[3] = { EGizmoAxis::X, EGizmoAxis::Y, EGizmoAxis::Z };
        constexpr int Segs = 48;
        for (int a = 0; a < 3; ++a)
        {
            const bool bLit = (LitAxis == RingAxes[a]);
            const ImU32 Col = bLit ? HighlightCol : BaseColors[a];
            const FVector U = Axes[(a + 1) % 3];
            const FVector V = Axes[(a + 2) % 3];
            for (int s = 0; s < Segs; ++s)
            {
                const float A0 = (static_cast<float>(s) / Segs) * 2.0f * UNICORN_PI;
                const float A1 = (static_cast<float>(s + 1) / Segs) * 2.0f * UNICORN_PI;
                ImVec2 P0, P1;
                if (ProjectWorldToScreen(Origin + (U * std::cos(A0) + V * std::sin(A0)) * RingR, View.ViewProjMatrixUnjittered, ImgPos, ImgSize, P0) &&
                    ProjectWorldToScreen(Origin + (U * std::cos(A1) + V * std::sin(A1)) * RingR, View.ViewProjMatrixUnjittered, ImgPos, ImgSize, P1))
                {
                    DL->AddLine(P0, P1, Col, bLit ? 3.5f : 2.2f);
                }
            }
        }
    }

    DL->PopClipRect();
    return (ActiveAxis != EGizmoAxis::None) || (HoveredAxis != EGizmoAxis::None && ImGui::IsMouseDown(ImGuiMouseButton_Left));
}

FViewportPanelResult SViewportPanel::Draw(
    void* ImGuiViewportTexId,
    const FIntPoint& CurrentRTSize,
    float Fps,
    const FRenderPipeline& Pipeline,
    FPinInspectSelection& InOutInspect,
    UWorld* World,
    uint64 SelectedNodeId,
    const FSceneView& SceneView,
    const FSceneGeometryStats& SceneStats,
    bool bShowSceneStatsHud,
    bool bAllowGizmo,
    bool bAllowHotkeys)
{
    FViewportPanelResult Res;
    ImGui::PushStyleVar(ImGuiStyleVar_WindowPadding, ImVec2(0.0f, 0.0f));
    const FString Title = LOCTEXT("Panel_Viewport", "主视口").ToString() + "###ViewportPanel";
    if (ImGui::Begin(Title.c_str()))
    {
        const ImVec2 Avail = ImGui::GetContentRegionAvail();
        const ImGuiIO& IO = ImGui::GetIO();
        const int32 TargetW = static_cast<int32>(std::round(Avail.x * IO.DisplayFramebufferScale.x));
        const int32 TargetH = static_cast<int32>(std::round(Avail.y * IO.DisplayFramebufferScale.y));
        if (TargetW >= 120 && TargetH >= 120)
        {
            Res.DesiredSize.X = TargetW;
            Res.DesiredSize.Y = TargetH;
        }
        else
        {
            Res.DesiredSize = CurrentRTSize;
        }

        const ImVec2 ImgPos = ImGui::GetCursorScreenPos();
        if (ImGuiViewportTexId)
        {
            ImGui::Image(reinterpret_cast<ImTextureID>(ImGuiViewportTexId), ImVec2(Avail.x, Avail.y));
        }
        Res.bHovered = ImGui::IsWindowHovered();

        // Hotkeys W/E/R switch Gizmo mode when RMB fly is inactive
        if (bAllowHotkeys && !IO.WantTextInput)
        {
            if (ImGui::IsKeyPressed(ImGuiKey_W)) GizmoMode = EGizmoMode::Translate;
            if (ImGui::IsKeyPressed(ImGuiKey_E)) GizmoMode = EGizmoMode::Rotate;
            if (ImGui::IsKeyPressed(ImGuiKey_R)) GizmoMode = EGizmoMode::Scale;
        }

        // Draw 3D Transform Gizmo for the currently selected Scene Node
        if (bAllowGizmo && World && SelectedNodeId != 0)
        {
            if (FSceneNode* SelNode = World->FindNode(SelectedNodeId))
            {
                Res.bGizmoActive = DrawAndInteractGizmo(
                    *World, *SelNode, SceneView,
                    ImgPos.x, ImgPos.y, Avail.x, Avail.y,
                    Res.bHovered, bAllowGizmo);
            }
        }

        // Subtle overlay badge (FPS, resolution, active pipeline)
        ImDrawList* DL = ImGui::GetWindowDrawList();
        char Overlay[256]{};
        if (Pipeline.GetGraphAsset().GetPipelineMode() == ERenderPipelineMode::RayTracing)
        {
            std::snprintf(Overlay, sizeof(Overlay), "FPS: %.1f | %dx%d | 纯光追: %s + %s (Accum=%u, SPP=%u)",
                Fps, CurrentRTSize.X, CurrentRTSize.Y,
                Pipeline.GetGraphAsset().GetStageImpl("RayTracingCore").c_str(),
                Pipeline.GetGraphAsset().GetStageImpl("RayTracingAccumulation").c_str(),
                Pipeline.ProgressiveAccumPass.GetAccumulatedFrames(),
                Pipeline.UnbiasedPathTracerPass.SamplesPerPixel);
        }
        else
        {
            std::snprintf(Overlay, sizeof(Overlay), "FPS: %.1f | %dx%d | %s + %s",
                Fps, CurrentRTSize.X, CurrentRTSize.Y,
                Pipeline.GetGraphAsset().GetStageImpl("Visibility").c_str(),
                Pipeline.GetGraphAsset().GetStageImpl("DeferredLighting").c_str());
        }
        const ImVec2 TextSize = ImGui::CalcTextSize(Overlay);
        DL->AddRectFilled(
            ImVec2(ImgPos.x + 8.0f, ImgPos.y + 8.0f),
            ImVec2(ImgPos.x + 20.0f + TextSize.x, ImgPos.y + 14.0f + TextSize.y),
            IM_COL32(16, 18, 24, 185), 4.0f);
        DL->AddText(ImVec2(ImgPos.x + 14.0f, ImgPos.y + 11.0f), IM_COL32(232, 238, 246, 255), Overlay);

        if (bShowSceneStatsHud)
        {
            auto FmtCount = [](uint64 N, char* Buf, size_t BufSz)
            {
                if (N >= 1000000ull) std::snprintf(Buf, BufSz, "%.2fM", static_cast<double>(N) / 1e6);
                else if (N >= 1000ull) std::snprintf(Buf, BufSz, "%.1fK", static_cast<double>(N) / 1e3);
                else std::snprintf(Buf, BufSz, "%llu", static_cast<unsigned long long>(N));
            };
            char TrisBuf[32], VisTrisBuf[32], VertsBuf[32];
            FmtCount(SceneStats.TotalTriangles, TrisBuf, sizeof(TrisBuf));
            FmtCount(SceneStats.VisibleTriangles, VisTrisBuf, sizeof(VisTrisBuf));
            FmtCount(SceneStats.TotalVertices, VertsBuf, sizeof(VertsBuf));
            char GeoOverlay[320]{};
            if (Pipeline.GetGraphAsset().GetPipelineMode() == ERenderPipelineMode::RayTracing)
            {
                std::snprintf(GeoOverlay, sizeof(GeoOverlay),
                    "TLAS 硬件光追 | 面片: %s | 顶点: %s | 实例: %u | 光追核心+大气/半透明/粒子/后处理",
                    TrisBuf, VertsBuf, SceneStats.TotalInstances);
            }
            else if (SceneStats.bHasGpuCullStats && SceneStats.TotalClusters > 0)
            {
                const float CullPct = (static_cast<float>(SceneStats.CulledClusters) / static_cast<float>(SceneStats.TotalClusters)) * 100.0f;
                std::snprintf(GeoOverlay, sizeof(GeoOverlay),
                    "面片: %s (可见 %s) | 顶点: %s | 实例: %u/%u | Clusters: %u/%u (剔除 %u, %.1f%%)",
                    TrisBuf, VisTrisBuf, VertsBuf,
                    SceneStats.VisibleInstances, SceneStats.TotalInstances,
                    SceneStats.VisibleClusters, SceneStats.TotalClusters,
                    SceneStats.CulledClusters, CullPct);
            }
            else
            {
                std::snprintf(GeoOverlay, sizeof(GeoOverlay), "面片: %s (可见 %s) | 顶点: %s | 实例: %u/%u (Meshlets %llu/%llu)",
                    TrisBuf, VisTrisBuf, VertsBuf,
                    SceneStats.VisibleInstances, SceneStats.TotalInstances,
                    static_cast<unsigned long long>(SceneStats.VisibleMeshlets),
                    static_cast<unsigned long long>(SceneStats.TotalMeshlets));
            }
            const ImVec2 GeoSz = ImGui::CalcTextSize(GeoOverlay);
            const float GeoY = ImgPos.y + 18.0f + TextSize.y;
            DL->AddRectFilled(
                ImVec2(ImgPos.x + 8.0f, GeoY),
                ImVec2(ImgPos.x + 20.0f + GeoSz.x, GeoY + 6.0f + GeoSz.y),
                IM_COL32(16, 18, 24, 175), 4.0f);
            DL->AddText(ImVec2(ImgPos.x + 14.0f, GeoY + 3.0f), IM_COL32(186, 224, 245, 255), GeoOverlay);
        }

        // Top-right Gizmo mode selector & standalone camera speed overlay
        const bool bShowGizmoBtns = bAllowGizmo && (Avail.x > 360.0f);
        const bool bShowCamSpeed = (World != nullptr) && (Avail.x > (bShowGizmoBtns ? 480.0f : 220.0f));
        if (bShowGizmoBtns || bShowCamSpeed)
        {
            const float BtnPadX = ImGui::GetStyle().FramePadding.x * 2.0f;
            const FString WLabel = LOCTEXT("Gizmo_Translate", "移动 (W)").ToString();
            const FString ELabel = LOCTEXT("Gizmo_Rotate", "旋转 (E)").ToString();
            const FString RLabel = LOCTEXT("Gizmo_Scale", "缩放 (R)").ToString();
            constexpr float BtnGap = 4.0f;
            constexpr float GroupGap = 8.0f;
            FString SpeedFmt;
            float SpeedWidgetW = 128.0f;
            if (bShowCamSpeed)
            {
                SpeedFmt = LOCTEXT("Viewport_CamSpeed_Fmt", "速度 %.0f cm/s").ToString();
                char SpeedTextBuf[128] = {};
                std::snprintf(SpeedTextBuf, sizeof(SpeedTextBuf), SpeedFmt.c_str(), World->Camera.MoveSpeed);
                SpeedWidgetW = std::max(128.0f, ImGui::CalcTextSize(SpeedTextBuf).x + 16.0f);
            }

            float TotalBarW = 0.0f;
            if (bShowGizmoBtns)
            {
                TotalBarW += (ImGui::CalcTextSize(WLabel.c_str()).x + BtnPadX)
                    + BtnGap + (ImGui::CalcTextSize(ELabel.c_str()).x + BtnPadX)
                    + BtnGap + (ImGui::CalcTextSize(RLabel.c_str()).x + BtnPadX);
            }
            if (bShowCamSpeed)
            {
                if (bShowGizmoBtns) TotalBarW += GroupGap;
                TotalBarW += SpeedWidgetW;
            }

            ImGui::SetCursorScreenPos(ImVec2(ImgPos.x + Avail.x - TotalBarW - 10.0f, ImgPos.y + 8.0f));
            if (bShowGizmoBtns)
            {
                auto DrawModeBtn = [&](const char* Label, EGizmoMode Mode)
                {
                    const bool bActive = (GizmoMode == Mode);
                    ImGui::PushStyleColor(ImGuiCol_Button, bActive ? ImVec4(0.18f, 0.52f, 0.85f, 0.92f) : ImVec4(0.12f, 0.14f, 0.18f, 0.82f));
                    if (ImGui::SmallButton(Label)) GizmoMode = Mode;
                    ImGui::PopStyleColor();
                };
                DrawModeBtn(WLabel.c_str(), EGizmoMode::Translate);
                ImGui::SameLine(0.0f, BtnGap);
                DrawModeBtn(ELabel.c_str(), EGizmoMode::Rotate);
                ImGui::SameLine(0.0f, BtnGap);
                DrawModeBtn(RLabel.c_str(), EGizmoMode::Scale);
            }

            if (bShowCamSpeed)
            {
                if (bShowGizmoBtns) ImGui::SameLine(0.0f, GroupGap);
                const FString SpeedTip = LOCTEXT("Viewport_CamSpeed_Tip", "鼠标滚轮调节相机移动速度 (最小 50 cm/s，无上限)\n支持拖拽或双击输入").ToString();
                ImGui::PushStyleVar(ImGuiStyleVar_FramePadding, ImVec2(6.0f, 1.0f));
                ImGui::PushStyleVar(ImGuiStyleVar_FrameRounding, 3.0f);
                ImGui::PushStyleColor(ImGuiCol_FrameBg, ImVec4(0.12f, 0.14f, 0.18f, 0.85f));
                ImGui::PushStyleColor(ImGuiCol_FrameBgHovered, ImVec4(0.18f, 0.24f, 0.32f, 0.92f));
                ImGui::PushStyleColor(ImGuiCol_FrameBgActive, ImVec4(0.18f, 0.52f, 0.85f, 0.92f));
                ImGui::SetNextItemWidth(SpeedWidgetW);
                const float DragSpeed = std::max(15.0f, World->Camera.MoveSpeed * 0.02f);
                ImGui::DragFloat(
                    "##ViewportCamSpeed",
                    &World->Camera.MoveSpeed,
                    DragSpeed,
                    FCameraState::MinMoveSpeed,
                    std::numeric_limits<float>::max(),
                    SpeedFmt.c_str(),
                    ImGuiSliderFlags_AlwaysClamp);
                ImGui::PopStyleColor(3);
                ImGui::PopStyleVar(2);
                if (ImGui::IsItemHovered())
                {
                    ImGui::SetTooltip("%s", SpeedTip.c_str());
                }
            }
        }

        if (InOutInspect.IsActive())
        {
            ImGui::SetCursorScreenPos(ImVec2(ImgPos.x + 10.0f, ImgPos.y + 38.0f));
            ImGui::PushStyleColor(ImGuiCol_Button, ImVec4(0.05f, 0.55f, 0.65f, 0.90f));
            const FString BtnText = "预览引脚: " + InOutInspect.PinName + "  [" +
                LOCTEXT("Toolbar_ClearInspect", "恢复最终画面").ToString() + "]";
            if (ImGui::Button(BtnText.c_str()))
            {
                InOutInspect.Clear();
            }
            ImGui::PopStyleColor();
        }
    }
    ImGui::End();
    ImGui::PopStyleVar();
    return Res;
}

// ============================================================================
// SOutlinerPanel (Hierarchical Scene Graph Tree + Add/Delete/Drag-Reparent)
// ============================================================================
bool SOutlinerPanel::NodeMatchesFilter(const UWorld& World, uint64 NodeId, const FString& FilterLower) const
{
    const FSceneNode* N = World.FindNode(NodeId);
    if (!N) return false;
    if (N->Type == ESceneNodeType::PostProcessAndGI || N->Type == ESceneNodeType::SkyAtmosphere)
        return false;
    if (FilterLower.empty()) return true;
    if (ToLowerAscii(N->Name).find(FilterLower) != FString::npos) return true;
    for (uint64 ChildId : N->ChildIds)
    {
        if (NodeMatchesFilter(World, ChildId, FilterLower)) return true;
    }
    return false;
}

void SOutlinerPanel::DrawNodeTree(UWorld& World, uint64 NodeId, const FString& FilterLower)
{
    FSceneNode* Node = World.FindNode(NodeId);
    if (!Node ||
        Node->Type == ESceneNodeType::PostProcessAndGI ||
        Node->Type == ESceneNodeType::SkyAtmosphere ||
        !NodeMatchesFilter(World, NodeId, FilterLower))
    {
        return;
    }

    ImGui::PushID(static_cast<int>(Node->Id));
    const bool bHasChildren = !Node->ChildIds.empty();
    ImGuiTreeNodeFlags Flags =
        ImGuiTreeNodeFlags_OpenOnArrow |
        ImGuiTreeNodeFlags_SpanAvailWidth |
        ImGuiTreeNodeFlags_DefaultOpen;
    if (!bHasChildren) Flags |= ImGuiTreeNodeFlags_Leaf | ImGuiTreeNodeFlags_NoTreePushOnOpen;
    if (SelectedNodeId == Node->Id) Flags |= ImGuiTreeNodeFlags_Selected;

    // Visibility / enable toggle dot
    ImGui::Checkbox("##en", &Node->bEnabled);
    ImGui::SameLine(0.0f, 4.0f);

    const char* Badge = NodeTypeBadge(Node->Type);
    ImGui::PushStyleColor(ImGuiCol_Text, Node->bEnabled ? NodeTypeColor(Node->Type) : IM_COL32(120, 126, 136, 180));
    char Label[256]{};
    std::snprintf(Label, sizeof(Label), "%s %s", Badge, Node->Name.c_str());
    const bool bOpen = ImGui::TreeNodeEx("##node", Flags, "%s", Label);
    ImGui::PopStyleColor();

    if (ImGui::IsItemClicked() && !ImGui::IsItemToggledOpen())
    {
        SelectedNodeId = Node->Id;
        bNodeJustClicked = true;
    }

    // Drag source for reparenting
    if (Node->Type != ESceneNodeType::Camera && Node->Type != ESceneNodeType::PostProcessAndGI)
    {
        if (ImGui::BeginDragDropSource(ImGuiDragDropFlags_None))
        {
            const uint64 PayloadId = Node->Id;
            ImGui::SetDragDropPayload("UNICORN_SCENE_NODE", &PayloadId, sizeof(PayloadId));
            ImGui::Text("移动节点: %s", Node->Name.c_str());
            ImGui::EndDragDropSource();
        }
    }

    // Drop target to make dragged node a child of this node
    if (ImGui::BeginDragDropTarget())
    {
        if (const ImGuiPayload* Payload = ImGui::AcceptDragDropPayload("UNICORN_SCENE_NODE"))
        {
            const uint64 DraggedId = *static_cast<const uint64*>(Payload->Data);
            World.ReparentNode(DraggedId, Node->Id);
        }
        ImGui::EndDragDropTarget();
    }

    // Right-click context menu
    if (ImGui::BeginPopupContextItem("##NodeCtx"))
    {
        SelectedNodeId = Node->Id;
        bNodeJustClicked = true;
        if (ImGui::MenuItem("在此节点下添加点光源 (带阴影)"))
        {
            if (FSceneNode* PL = World.AddPointLightNode(WorldPosOfNode(*Node) + FVector(0.0f, 120.0f, 80.0f), Node->Id, true))
                SelectedNodeId = PL->Id;
        }
        if (ImGui::MenuItem("在此节点下添加点光源 (无阴影)"))
        {
            if (FSceneNode* PL = World.AddPointLightNode(WorldPosOfNode(*Node) + FVector(0.0f, 120.0f, 80.0f), Node->Id, false))
                SelectedNodeId = PL->Id;
        }
        if (ImGui::MenuItem("在此节点下添加粒子发射器"))
        {
            if (FSceneNode* Em = World.AddParticleEmitterNode(WorldPosOfNode(*Node) + FVector(0.0f, 120.0f, 60.0f), Node->Id))
                SelectedNodeId = Em->Id;
        }
        if (ImGui::MenuItem("在此节点下添加公告牌"))
        {
            if (FSceneNode* BB = World.AddBillboardNode(WorldPosOfNode(*Node) + FVector(0.0f, 120.0f, 60.0f), Node->Id))
                SelectedNodeId = BB->Id;
        }
        if (ImGui::MenuItem("在此节点下添加贴花"))
        {
            if (FSceneNode* D = World.AddDecalNode(WorldPosOfNode(*Node) + FVector(0.0f, 120.0f, 0.0f), Node->Id))
                SelectedNodeId = D->Id;
        }
        if (ImGui::MenuItem("在此节点下添加半透明物体"))
        {
            if (FSceneNode* T = World.AddTranslucentNode(WorldPosOfNode(*Node) + FVector(0.0f, 120.0f, 60.0f), Node->Id))
                SelectedNodeId = T->Id;
        }
        if (ImGui::MenuItem("在此节点下添加骨骼角色"))
        {
            if (FSceneNode* Sk = World.AddSkeletalMeshNode(WorldPosOfNode(*Node) + FVector(0.0f, 120.0f, 0.0f), Node->Id))
                SelectedNodeId = Sk->Id;
        }
        if (ImGui::MenuItem("在此节点下添加植被簇"))
        {
            if (FSceneNode* V = World.AddVegetationNode(WorldPosOfNode(*Node) + FVector(0.0f, 120.0f, 0.0f), Node->Id))
                SelectedNodeId = V->Id;
        }
        if (ImGui::MenuItem("在此节点下添加分组"))
        {
            if (FSceneNode* F = World.CreateNode("新分组", ESceneNodeType::Folder, Node->Id))
                SelectedNodeId = F->Id;
        }
        if (Node->Type != ESceneNodeType::Camera && Node->Type != ESceneNodeType::PostProcessAndGI)
        {
            ImGui::Separator();
            if (ImGui::MenuItem("复制节点"))
            {
                if (FSceneNode* Copy = World.DuplicateNode(Node->Id))
                    SelectedNodeId = Copy->Id;
            }
        }
        if (Node->bRemovable)
        {
            ImGui::Separator();
            if (ImGui::MenuItem("删除节点"))
            {
                PendingDeleteNodeId = Node->Id;
            }
        }
        ImGui::EndPopup();
    }

    if (bHasChildren && bOpen)
    {
        // Copy child IDs in case context menu adds/deletes nodes during iteration
        const TArray<uint64> ChildrenCopy = Node->ChildIds;
        for (uint64 ChildId : ChildrenCopy)
        {
            DrawNodeTree(World, ChildId, FilterLower);
        }
        ImGui::TreePop();
    }

    ImGui::PopID();
}

void SOutlinerPanel::Draw(UWorld& World)
{
    const FString Title = LOCTEXT("Panel_Outliner", "场景大纲").ToString() + "###OutlinerPanel";
    if (!ImGui::Begin(Title.c_str()))
    {
        ImGui::End();
        return;
    }

    // Default selection to Primary Sun on startup (never select hidden pseudo-nodes)
    const FSceneNode* CurrSel = (SelectedNodeId != 0) ? World.FindNode(SelectedNodeId) : nullptr;
    if (!CurrSel ||
        CurrSel->Type == ESceneNodeType::PostProcessAndGI ||
        CurrSel->Type == ESceneNodeType::SkyAtmosphere)
    {
        SelectedNodeId = (World.PrimarySunNodeId != 0) ? World.PrimarySunNodeId : 0;
        if (SelectedNodeId == 0)
        {
            for (const auto& N : World.Nodes)
            {
                if (N && N->Type != ESceneNodeType::PostProcessAndGI && N->Type != ESceneNodeType::SkyAtmosphere)
                {
                    SelectedNodeId = N->Id;
                    break;
                }
            }
        }
    }

    // Top bar: "+ 添加节点" menu + search input
    if (ImGui::Button(LOCTEXT("Outliner_AddNode", "+ 添加节点").ToString().c_str()))
    {
        ImGui::OpenPopup("##AddSceneNodePopup");
    }
    if (ImGui::BeginPopup("##AddSceneNodePopup"))
    {
        const FVector SpawnPos = World.Camera.Position + FVector(
            std::cos(DegreesToRadians(World.Camera.YawDeg)) * 220.0f,
            std::sin(DegreesToRadians(World.Camera.YawDeg)) * 220.0f,
            40.0f);
        if (ImGui::MenuItem("点光源 (投射阴影)"))
        {
            if (FSceneNode* PL = World.AddPointLightNode(SpawnPos, World.RootLightsFolderId, true))
            {
                SelectedNodeId = PL->Id;
                bNodeJustClicked = true;
            }
        }
        if (ImGui::MenuItem("点光源 (无阴影)"))
        {
            if (FSceneNode* PL = World.AddPointLightNode(SpawnPos, World.RootLightsFolderId, false))
            {
                SelectedNodeId = PL->Id;
                bNodeJustClicked = true;
            }
        }
        if (ImGui::MenuItem("方向光 (DirectionalLight)"))
        {
            if (FSceneNode* DL = World.AddDirectionalLightNode(World.RootLightsFolderId))
            {
                SelectedNodeId = DL->Id;
                bNodeJustClicked = true;
            }
        }
        ImGui::Separator();
        if (ImGui::MenuItem("粒子发射器 (ParticleEmitter)"))
        {
            if (FSceneNode* Em = World.AddParticleEmitterNode(SpawnPos, World.RootEffectsFolderId))
            {
                SelectedNodeId = Em->Id;
                bNodeJustClicked = true;
            }
        }
        if (ImGui::MenuItem("公告牌 (Billboard)"))
        {
            if (FSceneNode* BB = World.AddBillboardNode(SpawnPos, World.RootEffectsFolderId))
            {
                SelectedNodeId = BB->Id;
                bNodeJustClicked = true;
            }
        }
        if (ImGui::MenuItem("延迟贴花 (Decal)"))
        {
            if (FSceneNode* D = World.AddDecalNode(FVector(SpawnPos.X, SpawnPos.Y, World.SceneBounds.Min.Z + 5.0f), World.RootEffectsFolderId))
            {
                SelectedNodeId = D->Id;
                bNodeJustClicked = true;
            }
        }
        if (ImGui::MenuItem("半透明物体 (TranslucentMesh)"))
        {
            if (FSceneNode* T = World.AddTranslucentNode(SpawnPos, World.RootEffectsFolderId))
            {
                SelectedNodeId = T->Id;
                bNodeJustClicked = true;
            }
        }
        if (ImGui::MenuItem("骨骼角色 (SkeletalMesh)"))
        {
            if (FSceneNode* Sk = World.AddSkeletalMeshNode(FVector(SpawnPos.X, SpawnPos.Y, World.SceneBounds.Min.Z), World.RootEffectsFolderId))
            {
                SelectedNodeId = Sk->Id;
                bNodeJustClicked = true;
            }
        }
        if (ImGui::MenuItem("植被簇 (Vegetation)"))
        {
            if (FSceneNode* V = World.AddVegetationNode(FVector(SpawnPos.X, SpawnPos.Y, World.SceneBounds.Min.Z), World.RootEffectsFolderId))
            {
                SelectedNodeId = V->Id;
                bNodeJustClicked = true;
            }
        }
        ImGui::Separator();
        if (ImGui::MenuItem("分组节点 (Folder)"))
        {
            if (FSceneNode* F = World.CreateNode("新分组", ESceneNodeType::Folder, 0))
            {
                SelectedNodeId = F->Id;
                bNodeJustClicked = true;
            }
        }
        ImGui::EndPopup();
    }

    ImGui::SameLine();
    ImGui::SetNextItemWidth(ImGui::GetContentRegionAvail().x);
    ImGui::InputTextWithHint("##SearchNodes", LOCTEXT("Outliner_Search", "搜索节点...").ToString().c_str(), SearchBuf, sizeof(SearchBuf));
    ImGui::Separator();

    const FString FilterLower = ToLowerAscii(SearchBuf);
    const TArray<FSceneNode*> Roots = World.GetRootNodes();
    for (FSceneNode* Root : Roots)
    {
        if (Root) DrawNodeTree(World, Root->Id, FilterLower);
    }

    // Empty area drop target moves dragged node to root
    ImVec2 Remain = ImGui::GetContentRegionAvail();
    if (Remain.y > 16.0f)
    {
        ImGui::InvisibleButton("##RootDropZone", ImVec2(std::max(10.0f, Remain.x), Remain.y));
        if (ImGui::BeginDragDropTarget())
        {
            if (const ImGuiPayload* Payload = ImGui::AcceptDragDropPayload("UNICORN_SCENE_NODE"))
            {
                const uint64 DraggedId = *static_cast<const uint64*>(Payload->Data);
                World.ReparentNode(DraggedId, 0);
            }
            ImGui::EndDragDropTarget();
        }
    }

    if (PendingDeleteNodeId != 0)
    {
        const uint64 ToDel = PendingDeleteNodeId;
        PendingDeleteNodeId = 0;
        if (World.DeleteNode(ToDel) && SelectedNodeId == ToDel)
        {
            SelectedNodeId = World.PrimarySunNodeId;
        }
    }

    ImGui::End();
}

// ============================================================================
// SDetailsPanel (Context-Sensitive Inspector: Scene Node OR Render Stage)
// ============================================================================
namespace
{
    void DrawRenderStageInspectorBody(
        UWorld& World,
        FRenderPipeline& Pipeline,
        const FGPUScene& GPUScene,
        FString& InOutSelectedStageId)
    {
        auto& Registry = FRenderStageRegistry::Get();
        auto& Graph = Pipeline.GetGraphAsset();
        const auto& AllSlots = Registry.GetAllStageSlots();
        if (AllSlots.empty())
        {
            ImGui::TextDisabled("暂无已注册的渲染阶段。");
            return;
        }

        // 0. Top-level Pipeline Mode Switcher (Rasterization vs Standalone Pure RayTracing)
        ERenderPipelineMode ActiveMode = Graph.GetPipelineMode();
        ImGui::TextUnformatted("渲染管线模式");
        const bool bRaster = (ActiveMode == ERenderPipelineMode::Rasterization);
        if (bRaster) ImGui::PushStyleColor(ImGuiCol_Button, ImVec4(0.18f, 0.45f, 0.68f, 1.0f));
        if (ImGui::Button("光栅化管线", ImVec2(ImGui::GetContentRegionAvail().x * 0.48f, 0.0f)))
        {
            if (!bRaster)
            {
                Graph.SetPipelineMode(ERenderPipelineMode::Rasterization);
                Pipeline.ResetHistoryResources();
                ActiveMode = ERenderPipelineMode::Rasterization;
                InOutSelectedStageId = "Visibility";
            }
        }
        if (bRaster) ImGui::PopStyleColor();
        ImGui::SameLine();
        if (!bRaster) ImGui::PushStyleColor(ImGuiCol_Button, ImVec4(0.68f, 0.36f, 0.14f, 1.0f));
        if (ImGui::Button("纯光追管线", ImVec2(-1.0f, 0.0f)))
        {
            if (bRaster)
            {
                Graph.SetPipelineMode(ERenderPipelineMode::RayTracing);
                Pipeline.ResetHistoryResources();
                ActiveMode = ERenderPipelineMode::RayTracing;
                InOutSelectedStageId = "RayTracingCore";
            }
        }
        if (!bRaster) ImGui::PopStyleColor();
        if (ActiveMode == ERenderPipelineMode::RayTracing)
        {
            ImGui::TextDisabled("纯光追独立模式（零光栅化，用于 Ground Truth 参考）。");
        }
        ImGui::Separator();

        // Filter stages strictly to the active pipeline domain
        TArray<FRenderStageSlot> Slots;
        for (const auto& S : AllSlots)
        {
            if (IsStageActiveInMode(S.Domain, ActiveMode))
            {
                Slots.push_back(S);
            }
        }
        if (Slots.empty())
        {
            ImGui::TextDisabled("当前管线暂无可用阶段。");
            return;
        }

        const FRenderStageSlot* ActiveSlot = nullptr;
        for (const auto& S : Slots)
        {
            if (S.StageId == InOutSelectedStageId) { ActiveSlot = &S; break; }
        }
        if (!ActiveSlot)
        {
            ActiveSlot = &Slots[0];
            InOutSelectedStageId = ActiveSlot->StageId;
        }

        // 1. Stage selector (filtered to active pipeline mode)
        const FString StagePreview = ActiveSlot->DisplayName.ToString() + " (" + ActiveSlot->StageId + ")";
        if (ImGui::BeginCombo("当前阶段", StagePreview.c_str()))
        {
            for (const auto& S : Slots)
            {
                const bool bSel = (S.StageId == InOutSelectedStageId);
                const FString Label = S.DisplayName.ToString() + " (" + S.StageId + ")";
                if (ImGui::Selectable(Label.c_str(), bSel))
                {
                    InOutSelectedStageId = S.StageId;
                    ActiveSlot = &S;
                }
                if (bSel) ImGui::SetItemDefaultFocus();
            }
            ImGui::EndCombo();
        }

        // 2. Active implementation switcher
        const FString CurrentImpl = Graph.GetStageImpl(ActiveSlot->StageId, "NullRenderPass");
        const FRenderPass* ActivePass = Pipeline.GetPassByTypeName(ActiveSlot->StageId, CurrentImpl);
        if (ImGui::BeginCombo("当前实现", CurrentImpl.c_str()))
        {
            for (const auto& ImplName : ActiveSlot->AvailablePassTypeNames)
            {
                const FRenderPass* P = Pipeline.GetPassByTypeName(ActiveSlot->StageId, ImplName);
                const FString Label = P ? (P->GetDesc().DisplayName.ToString() + " (" + ImplName + ")") : ImplName;
                const bool bSel = (CurrentImpl == ImplName);
                if (ImGui::Selectable(Label.c_str(), bSel))
                {
                    Graph.SetStageImpl(ActiveSlot->StageId, ImplName);
                    if (ActiveSlot->StageId == "GIDenoiser" || ActiveSlot->StageId == "TemporalAA")
                    {
                        FNvidiaDLSSContext::Get().RequestHistoryReset();
                    }
                }
                if (bSel) ImGui::SetItemDefaultFocus();
            }
            if (ActiveSlot->bAllowNullImplementation)
            {
                ImGui::Separator();
                const bool bSel = (CurrentImpl == "NullRenderPass");
                if (ImGui::Selectable("NullRenderPass (关闭 / 零开销直通)", bSel))
                {
                    Graph.SetStageImpl(ActiveSlot->StageId, "NullRenderPass");
                    if (ActiveSlot->StageId == "GIDenoiser" || ActiveSlot->StageId == "TemporalAA")
                    {
                        FNvidiaDLSSContext::Get().RequestHistoryReset();
                    }
                }
            }
            ImGui::EndCombo();
        }

        if (ActivePass)
        {
            ImGui::Spacing();
            ImGui::TextWrapped("%s", ActivePass->GetDesc().BriefDescription.ToString().c_str());
        }
        ImGui::Separator();

        if (CurrentImpl == "NullRenderPass")
        {
            ImGui::TextDisabled("当前阶段已关闭（NullRenderPass 零开销直通）。");
            return;
        }

        // 3. STRICTLY show only the currently selected algorithm's configuration
        const FString& StageId = ActiveSlot->StageId;
        if (StageId == "SkeletalSkinning")
        {
            ImGui::TextDisabled("活跃骨骼角色: %zu", World.Scene.SkeletalMeshes.size());
            ImGui::Checkbox("播放动画序列", &World.AnimationSequence.bPlaying);
        }
        else if (StageId == "Visibility")
        {
            ImGui::TextDisabled("唯一模型: %u | 实例: %u", GPUScene.GetUniqueModelCount(), GPUScene.GetInstanceCount());
            if (CurrentImpl == "GPUDrivenVisibilityPass")
            {
                const auto Cull = Pipeline.GetGPUCullStats();
                if (Cull.TotalClusters > 0)
                {
                    const float CullRate = 100.0f * (1.0f - static_cast<float>(Cull.VisibleClusters) / static_cast<float>(Cull.TotalClusters));
                    ImGui::TextDisabled("Clusters: %u / %u (剔除 %.1f%%)", Cull.VisibleClusters, Cull.TotalClusters, CullRate);
                }
            }
            ImGui::Checkbox("播放动画序列", &World.AnimationSequence.bPlaying);
        }
        else if (StageId == "DeferredDecal")
        {
            ImGui::TextDisabled("活跃延迟贴花: %zu", World.Scene.Decals.size());
        }
        else if (StageId == "RayTracingCore")
        {
            if (CurrentImpl == "UnbiasedPathTracerPass")
            {
                ImGui::TextColored(ImVec4(0.95f, 0.78f, 0.35f, 1.0f), "算法: 单向蒙特卡洛路径追踪");
                ImGui::TextDisabled("Unidirectional PT + RIS-NEE + Balance MIS + RR");
            }
            else
            {
                ImGui::TextColored(ImVec4(0.95f, 0.78f, 0.35f, 1.0f), "算法: 直接光线追踪");
                ImGui::TextDisabled("Direct RT + RIS-NEE + 硬件阴影射线");
            }
            int32 Spp = static_cast<int32>(Pipeline.UnbiasedPathTracerPass.SamplesPerPixel);
            if (ImGui::SliderInt("每像素采样数 (SPP)", &Spp, 1, 16))
            {
                Pipeline.UnbiasedPathTracerPass.SamplesPerPixel = static_cast<uint32>(Spp);
                Pipeline.ProgressiveAccumPass.ResetHistoryResources();
            }
            if (CurrentImpl == "UnbiasedPathTracerPass")
            {
                int32 Bounces = static_cast<int32>(Pipeline.UnbiasedPathTracerPass.MaxBounces);
                if (ImGui::SliderInt("最大弹射次数", &Bounces, 1, 16))
                {
                    Pipeline.UnbiasedPathTracerPass.MaxBounces = static_cast<uint32>(Bounces);
                    Pipeline.ProgressiveAccumPass.ResetHistoryResources();
                }
                int32 RRStart = static_cast<int32>(Pipeline.UnbiasedPathTracerPass.RRStartBounce);
                if (ImGui::SliderInt("Russian Roulette 起始弹射", &RRStart, 1, 8))
                {
                    Pipeline.UnbiasedPathTracerPass.RRStartBounce = static_cast<uint32>(RRStart);
                    Pipeline.ProgressiveAccumPass.ResetHistoryResources();
                }
            }
            if (ImGui::Checkbox("启用自发光 NEE + MIS", &Pipeline.UnbiasedPathTracerPass.bEnableEmissiveNEE))
            {
                Pipeline.ProgressiveAccumPass.ResetHistoryResources();
            }
            if (Pipeline.UnbiasedPathTracerPass.bEnableEmissiveNEE)
            {
                int32 RisM = static_cast<int32>(Pipeline.UnbiasedPathTracerPass.EmissiveRISCandidates);
                if (ImGui::SliderInt("RIS 自发光候选数 (M)", &RisM, 1, 64))
                {
                    Pipeline.UnbiasedPathTracerPass.EmissiveRISCandidates = static_cast<uint32>(RisM);
                    Pipeline.ProgressiveAccumPass.ResetHistoryResources();
                }
            }
            if (ImGui::Checkbox("启用物理天空环境光", &Pipeline.UnbiasedPathTracerPass.bEnableSky))
            {
                Pipeline.ProgressiveAccumPass.ResetHistoryResources();
            }
            ImGui::TextDisabled("硬件光追 (RayQuery): %s", Pipeline.UnbiasedPathTracerPass.IsHardwareRayQueryAvailable() ? "可用" : "不可用");
        }
        else if (StageId == "RayTracingAccumulation")
        {
            const uint32 AccumF = Pipeline.ProgressiveAccumPass.GetAccumulatedFrames();
            const uint32 TotalSamples = AccumF * Pipeline.UnbiasedPathTracerPass.SamplesPerPixel;
            ImGui::Text("已累积帧数: %u (总样本: %u SPP)", AccumF, TotalSamples);
            int32 MaxF = static_cast<int32>(Pipeline.ProgressiveAccumPass.MaxAccumFrames);
            if (ImGui::InputInt("最大累积帧 (0=无限)", &MaxF))
            {
                Pipeline.ProgressiveAccumPass.MaxAccumFrames = static_cast<uint32>(std::max(0, MaxF));
            }
            if (ImGui::Button("重置累积缓冲"))
            {
                Pipeline.ProgressiveAccumPass.ResetHistoryResources();
            }
        }
        else if (StageId == "Shadow")
        {
            auto& ShadowPass = Pipeline.CascadedShadowPass;
            uint32 ShadowPointLights = 0;
            for (const auto& L : World.Scene.PointLights)
                if (L.bCastShadow && L.Intensity > 0.0f) ++ShadowPointLights;
            ImGui::TextDisabled("CSM 级联阴影: 4 级 (4096 图集)");
            ImGui::TextDisabled("阴影点光源: %u / %u", std::min(ShadowPointLights, FCascadedShadowPass::MaxPointShadowLights), FCascadedShadowPass::MaxPointShadowLights);
            ImGui::Checkbox("启用所有点光源", &World.bEnablePointLights);
            ImGui::SliderFloat("点光源全局倍率", &World.PointLightIntensityScale, 0.0f, 4.0f);

            ImGui::Separator();
            ImGui::Checkbox("启用 GPU-Driven 阴影剔除", &ShadowPass.bUseGPUDriven);
            if (ShadowPass.bUseGPUDriven)
            {
                int ModeIdx = static_cast<int>(ShadowPass.CullingContextMode);
                const char* ModeItems[] = {
                    "共用单份上下文 (依次剔除 / 省显存)",
                    "每 Pass 独立上下文 (并行剔除 / 空间换时间)"
                };
                if (ImGui::Combo("剔除上下文模式", &ModeIdx, ModeItems, 2))
                {
                    ShadowPass.CullingContextMode = static_cast<EShadowCullingContextMode>(ModeIdx);
                }
                ImGui::TextDisabled("执行路径: %s",
                    ShadowPass.IsUsingMeshShader() ? "VK_EXT_mesh_shader (Task+Mesh)" : "DrawIndexedIndirectCount");

                const FShadowCullStats SStats = ShadowPass.GetLastCullStats();
                if (SStats.bValid)
                {
                    ImGui::TextDisabled("活跃上下文: %u 份 (%.2f MB) | 总簇: %u",
                        SStats.ContextCount,
                        static_cast<double>(SStats.CullContextBytes) / (1024.0 * 1024.0),
                        SStats.TotalClusters);
                    for (uint32 c = 0; c < FCascadedShadowPass::CascadeCount; ++c)
                    {
                        const float Pct = (SStats.TotalClusters > 0)
                            ? (100.0f * (1.0f - static_cast<float>(SStats.CascadeVisible[c]) / static_cast<float>(SStats.TotalClusters)))
                            : 0.0f;
                        ImGui::TextDisabled("  CSM %u: %u / %u (剔除 %.1f%%)",
                            c, SStats.CascadeVisible[c], SStats.TotalClusters, std::max(0.0f, Pct));
                    }
                    for (uint32 l = 0; l < SStats.PointLightCount; ++l)
                    {
                        ImGui::TextDisabled("  点光源 %u (6面累计): %u 簇", l, SStats.PointLightVisible[l]);
                    }
                }
            }

            if (GDynamicRHI)
            {
                ImGui::Separator();
                ImGui::TextDisabled("分阴影 Pass GPU 耗时:");
                const char* ShadowPassNames[] = {
                    "Shadow_ParallelCull", "Shadow_CSM_Clear",
                    "Shadow_CSM_Cascade0", "Shadow_CSM_Cascade1", "Shadow_CSM_Cascade2", "Shadow_CSM_Cascade3",
                    "Shadow_PointLight_0", "Shadow_PointLight_1", "Shadow_PointLight_2", "Shadow_PointLight_3",
                    "Shadow_PointLight_4", "Shadow_PointLight_5", "Shadow_PointLight_6", "Shadow_PointLight_7"
                };
                bool bAnyTiming = false;
                for (const char* PName : ShadowPassNames)
                {
                    float Ms = 0.0f;
                    if (GDynamicRHI->TryGetPassGpuTimeMs(PName, Ms))
                    {
                        ImGui::Text("  %s: %.3f ms", PName, Ms);
                        bAnyTiming = true;
                    }
                }
                if (!bAnyTiming)
                {
                    ImGui::TextDisabled("  (等待 GPU 时间戳回读)");
                }
            }
        }
        else if (StageId == "DeferredLighting")
        {
            ImGui::Checkbox("启用所有点光源", &World.bEnablePointLights);
            ImGui::SliderFloat("点光源全局倍率", &World.PointLightIntensityScale, 0.0f, 4.0f);
            ImGui::TextDisabled("当前活跃点光源: %zu", World.Scene.PointLights.size());
        }
        else if (StageId == "GlobalIllumination")
        {
            float GIInt = Pipeline.GetGIIntensity();
            if (ImGui::SliderFloat("GI 强度", &GIInt, 0.0f, 3.0f))
            {
                Pipeline.SetGIIntensity(GIInt);
            }
            int MaxBounces = static_cast<int>(Pipeline.GetGIMaxBounces());
            if (ImGui::SliderInt("GI 弹射次数", &MaxBounces, 1, 8))
            {
                Pipeline.SetGIMaxBounces(static_cast<uint32>(MaxBounces));
            }
            ImGui::Separator();

            if (CurrentImpl == "ReSTIRGIPass")
            {
                ImGui::TextDisabled("后端: %s",
                    Pipeline.ReSTIRGIPass.IsUsingHardwareRayQuery() ? "VK_KHR_ray_query 硬件光追" : "SS-ReSTIR (屏幕空间回退)");
                ImGui::TextDisabled("自发光三角形光源: %u (NEE + MIS)", GPUScene.GetEmissiveTriangleCount());
                ImGui::SliderFloat("射线半径 (cm)", &Pipeline.ReSTIRGIPass.RayRadiusCm, 60.0f, 1200.0f);
                ImGui::SliderFloat("厚度阈值 (cm)", &Pipeline.ReSTIRGIPass.ThicknessCm, 10.0f, 200.0f);
                int Steps = static_cast<int>(Pipeline.ReSTIRGIPass.RaySteps);
                if (ImGui::SliderInt("SS 步进次数", &Steps, 8, 32))
                {
                    Pipeline.ReSTIRGIPass.RaySteps = static_cast<uint32>(Steps);
                }
                if (ImGui::SmallButton("重置 ReSTIR 历史"))
                {
                    Pipeline.ReSTIRGIPass.ResetHistoryResources();
                }
            }
            else if (CurrentImpl == "SSGIPass")
            {
                ImGui::SliderFloat("SSGI 半径 (cm)", &Pipeline.SSGIPass.RayRadiusCm, 60.0f, 800.0f);
                ImGui::SliderFloat("厚度阈值 (cm)", &Pipeline.SSGIPass.ThicknessCm, 10.0f, 200.0f);
                int Steps = static_cast<int>(Pipeline.SSGIPass.RaySteps);
                if (ImGui::SliderInt("步进次数", &Steps, 4, 32))
                {
                    Pipeline.SSGIPass.RaySteps = static_cast<uint32>(Steps);
                }
                if (ImGui::SmallButton("重置 SSGI 历史"))
                {
                    Pipeline.SSGIPass.ResetHistoryResources();
                }
            }
            else if (CurrentImpl == "DDGIPass")
            {
                ImGui::TextDisabled("后端: %s",
                    Pipeline.DDGIPass.IsUsingHardwareRayQuery() ? "VK_KHR_ray_query 硬件光追" : "32x16x32 体素回退");
                ImGui::SliderFloat("DDGI 滞后系数", &Pipeline.DDGIPass.Hysteresis, 0.50f, 0.99f);
                ImGui::SliderFloat("DDGI 法线偏移 (cm)", &Pipeline.DDGIPass.NormalBiasCm, 1.0f, 40.0f);
            }
            else if (CurrentImpl == "HybridGIPass")
            {
                if (ImGui::CollapsingHeader("SSGI 近场参数", ImGuiTreeNodeFlags_DefaultOpen))
                {
                    ImGui::SliderFloat("SSGI 半径 (cm)", &Pipeline.SSGIPass.RayRadiusCm, 60.0f, 800.0f);
                    ImGui::SliderFloat("厚度阈值 (cm)", &Pipeline.SSGIPass.ThicknessCm, 10.0f, 200.0f);
                    int Steps = static_cast<int>(Pipeline.SSGIPass.RaySteps);
                    if (ImGui::SliderInt("步进次数", &Steps, 4, 32))
                    {
                        Pipeline.SSGIPass.RaySteps = static_cast<uint32>(Steps);
                    }
                    if (ImGui::SmallButton("重置 SSGI 历史"))
                    {
                        Pipeline.SSGIPass.ResetHistoryResources();
                    }
                }
                if (ImGui::CollapsingHeader("DDGI 远场参数", ImGuiTreeNodeFlags_DefaultOpen))
                {
                    ImGui::TextDisabled("后端: %s",
                        Pipeline.DDGIPass.IsUsingHardwareRayQuery() ? "VK_KHR_ray_query 硬件光追" : "32x16x32 体素回退");
                    ImGui::SliderFloat("DDGI 滞后系数", &Pipeline.DDGIPass.Hysteresis, 0.50f, 0.99f);
                    ImGui::SliderFloat("DDGI 法线偏移 (cm)", &Pipeline.DDGIPass.NormalBiasCm, 1.0f, 40.0f);
                }
            }
        }
        else if (StageId == "GIDenoiser")
        {
            if (CurrentImpl == "DLRRDenoiserPass")
            {
                auto& DLSS = FNvidiaDLSSContext::Get();
                const char* QualItems[] = { "DLAA (1.0x)", "Quality (0.67x)", "Balanced (0.58x)", "Performance (0.50x)", "UltraPerformance (0.33x)" };
                int QualIdx = static_cast<int>(DLSS.GetQualityMode());
                if (ImGui::Combo("DLRR 质量档位", &QualIdx, QualItems, 5))
                {
                    DLSS.SetQualityMode(static_cast<EDLSSQualityMode>(QualIdx));
                    DLSS.RequestHistoryReset();
                }
                bool bAutoExp = DLSS.GetAutoExposure();
                if (ImGui::Checkbox("自动曝光 (AutoExposure)", &bAutoExp))
                    DLSS.SetAutoExposure(bAutoExp);
                if (ImGui::SmallButton("重置 DLRR 历史"))
                    DLSS.RequestHistoryReset();

                if (DLSS.IsRayReconAvailable())
                    ImGui::TextColored(ImVec4(0.35f, 0.92f, 0.55f, 1.0f), "硬件状态: DLRR Active");
                else
                    ImGui::TextColored(ImVec4(0.96f, 0.62f, 0.04f, 1.0f), "硬件状态: [Stub / Fallback] 未链接 NGX SDK，当前回退至 SVGF");
            }
            else
            {
                ImGui::TextDisabled("当前传统降噪器: %s", CurrentImpl.c_str());
                if (ImGui::SmallButton("重置降噪历史"))
                {
                    Pipeline.ResetHistoryResources();
                }
            }
        }
        else if (StageId == "LightingComposite")
        {
            float GIInt = Pipeline.GetGIIntensity();
            if (ImGui::SliderFloat("GI 合成强度", &GIInt, 0.0f, 3.0f))
            {
                Pipeline.SetGIIntensity(GIInt);
            }
            ImGui::TextDisabled("当前活跃点光源: %zu", World.Scene.PointLights.size());
        }
        else if (StageId == "SkyAndCloud")
        {
            FSceneNode* SkyNode = World.FindNode(World.SkyAtmosphereNodeId);
            if (!SkyNode)
            {
                for (auto& N : World.Nodes)
                {
                    if (N && N->Type == ESceneNodeType::SkyAtmosphere)
                    {
                        SkyNode = N.get();
                        World.SkyAtmosphereNodeId = N->Id;
                        break;
                    }
                }
            }
            if (SkyNode)
            {
                ImGui::Checkbox("启用大气与体积云", &SkyNode->bEnabled);
                ImGui::SliderFloat("云量覆盖率", &SkyNode->CloudCoverage, 0.0f, 1.0f);
                ImGui::SliderFloat("云层密度", &SkyNode->CloudDensity, 0.0f, 2.5f);
                ImGui::SliderFloat("风速", &SkyNode->WindSpeed, 0.0f, 6.0f);
                ImGui::SliderFloat("空气透视雾浓度", &SkyNode->AerialFogDensity, 0.0f, 0.0005f, "%.6f");
            }
            else if (ImGui::Button("创建并启用大气与体积云参数"))
            {
                World.AddSkyAtmosphereNode(0);
            }
        }
        else if (StageId == "Translucency")
        {
            ImGui::TextDisabled("活跃半透明物体: %zu", World.Scene.TranslucentObjects.size());
        }
        else if (StageId == "ParticleAndBillboard")
        {
            ImGui::TextDisabled("活跃粒子发射器: %zu | 公告牌: %zu", World.Scene.ParticleEmitters.size(), World.Scene.Billboards.size());
        }
        else if (StageId == "TemporalAA")
        {
            if (CurrentImpl == "TAAPass")
            {
                ImGui::SliderFloat("TAA 历史权重", &Pipeline.TAAPass.HistoryWeight, 0.0f, 0.98f);
                ImGui::SliderFloat("TAA RCAS 锐化", &Pipeline.TAAPass.Sharpness, 0.0f, 1.0f);
            }
            else if (CurrentImpl == "DLSSPass")
            {
                auto& DLSS = FNvidiaDLSSContext::Get();
                const char* QualItems[] = { "DLAA (1.0x)", "Quality (0.67x)", "Balanced (0.58x)", "Performance (0.50x)", "UltraPerformance (0.33x)" };
                int QualIdx = static_cast<int>(DLSS.GetQualityMode());
                if (ImGui::Combo("DLSS 质量档位", &QualIdx, QualItems, 5))
                {
                    DLSS.SetQualityMode(static_cast<EDLSSQualityMode>(QualIdx));
                    DLSS.RequestHistoryReset();
                }
                float Sharp = DLSS.GetSharpness();
                if (ImGui::SliderFloat("DLSS 锐化", &Sharp, 0.0f, 1.0f))
                    DLSS.SetSharpness(Sharp);
                bool bAutoExp = DLSS.GetAutoExposure();
                if (ImGui::Checkbox("自动曝光 (AutoExposure)", &bAutoExp))
                    DLSS.SetAutoExposure(bAutoExp);
                ImGui::SameLine();
                if (ImGui::SmallButton("重置时域历史"))
                    DLSS.RequestHistoryReset();

                const FDLSSOptimalSettings Opt = DLSS.GetOptimalSettings(FIntPoint(1280, 720), DLSS.GetQualityMode());
                ImGui::TextDisabled("基准分辨率: %dx%d -> %dx%d | MipBias=%.2f | Halton=%u",
                    Opt.RenderSize.X, Opt.RenderSize.Y, Opt.DisplaySize.X, Opt.DisplaySize.Y,
                    Opt.MipLodBias, Opt.HaltonPhaseCount);
                if (DLSS.IsSuperResAvailable() || DLSS.IsRayReconAvailable())
                {
                    ImGui::TextColored(ImVec4(0.35f, 0.92f, 0.55f, 1.0f),
                        "硬件状态: SR=%s | RR(DLRR)=%s",
                        DLSS.IsSuperResAvailable() ? "Active" : "Fallback",
                        DLSS.IsRayReconAvailable() ? "Active" : "Fallback");
                }
                else
                {
                    ImGui::TextColored(ImVec4(0.96f, 0.62f, 0.04f, 1.0f),
                        "硬件状态: [Stub / Fallback] 未链接 NGX SDK，当前回退至 TAA");
                }
            }
        }
        else if (StageId == "PostProcess")
        {
            float Exp = Pipeline.GetExposure();
            if (ImGui::SliderFloat("曝光度 (Exposure)", &Exp, 0.1f, 16.0f))
            {
                Pipeline.SetExposure(Exp);
            }
            ImGui::Checkbox("启用 HDR Bloom", &Pipeline.ToneMapPass.bEnableBloom);
            ImGui::SliderFloat("Bloom 阈值", &Pipeline.ToneMapPass.BloomThreshold, 0.2f, 4.0f);
            ImGui::SliderFloat("Bloom 强度", &Pipeline.ToneMapPass.BloomIntensity, 0.0f, 1.2f);
        }
    }
}

void SDetailsPanel::Draw(
    UWorld& World,
    FRenderPipeline& Pipeline,
    const FGPUScene& GPUScene,
    uint64& InOutSelectedNodeId,
    FString& InOutSelectedStageId,
    EInspectorMode& InOutMode,
    bool bRequestFocus)
{
    if (bRequestFocus)
    {
        ImGui::SetNextWindowFocus();
    }

    const FString Title = LOCTEXT("Panel_Details", "属性检视器").ToString() + "###DetailsPanel";
    if (!ImGui::Begin(Title.c_str()))
    {
        ImGui::End();
        return;
    }

    // Compact mode toggle bar: Scene Node vs Render Stage
    const bool bNodeMode = (InOutMode == EInspectorMode::SceneNode);
    const float AvailW = ImGui::GetContentRegionAvail().x;
    const float HalfBtnW = std::max(60.0f, (AvailW - ImGui::GetStyle().ItemSpacing.x) * 0.5f);
    ImGui::PushStyleColor(ImGuiCol_Button, bNodeMode ? ImVec4(0.18f, 0.52f, 0.85f, 0.92f) : ImVec4(0.16f, 0.18f, 0.22f, 0.85f));
    if (ImGui::Button("场景节点", ImVec2(HalfBtnW, 0.0f)))
    {
        InOutMode = EInspectorMode::SceneNode;
    }
    ImGui::PopStyleColor();
    ImGui::SameLine();
    ImGui::PushStyleColor(ImGuiCol_Button, !bNodeMode ? ImVec4(0.18f, 0.52f, 0.85f, 0.92f) : ImVec4(0.16f, 0.18f, 0.22f, 0.85f));
    if (ImGui::Button("渲染阶段", ImVec2(HalfBtnW, 0.0f)))
    {
        InOutMode = EInspectorMode::RenderStage;
    }
    ImGui::PopStyleColor();
    ImGui::Separator();

    ImGui::PushItemWidth(std::max(80.0f, ImGui::GetContentRegionAvail().x * 0.56f));

    if (InOutMode == EInspectorMode::RenderStage)
    {
        DrawRenderStageInspectorBody(World, Pipeline, GPUScene, InOutSelectedStageId);
        ImGui::PopItemWidth();
        ImGui::End();
        return;
    }

    FSceneNode* Node = World.FindNode(InOutSelectedNodeId);
    if (!Node)
    {
        ImGui::TextDisabled("请在左侧场景大纲中选择一个节点。");
        ImGui::PopItemWidth();
        ImGui::End();
        return;
    }

    // Node header: type badge, editable name, enabled toggle, delete button
    ImGui::TextColored(ImGui::ColorConvertU32ToFloat4(NodeTypeColor(Node->Type)),
        "%s %s", NodeTypeBadge(Node->Type), NodeTypeFullName(Node->Type));

    char NameBuf[128]{};
    std::strncpy(NameBuf, Node->Name.c_str(), sizeof(NameBuf) - 1);
    if (ImGui::InputText("名称", NameBuf, sizeof(NameBuf)))
    {
        Node->Name = NameBuf;
    }
    ImGui::Checkbox("启用节点", &Node->bEnabled);
    if (Node->bRemovable)
    {
        ImGui::SameLine();
        ImGui::PushStyleColor(ImGuiCol_Button, ImVec4(0.65f, 0.18f, 0.18f, 0.90f));
        if (ImGui::SmallButton("删除节点"))
        {
            const uint64 ToDel = Node->Id;
            if (World.DeleteNode(ToDel))
            {
                InOutSelectedNodeId = World.PrimarySunNodeId;
                ImGui::PopStyleColor();
                ImGui::PopItemWidth();
                ImGui::End();
                return;
            }
        }
        ImGui::PopStyleColor();
    }

    ImGui::Separator();

    // Every node owns a Transform component (skip for global singletons)
    if (Node->Type != ESceneNodeType::PostProcessAndGI && Node->Type != ESceneNodeType::SkyAtmosphere)
    {
        if (ImGui::CollapsingHeader(LOCTEXT("Details_Transform", "变换组件 (Transform)").ToString().c_str(), ImGuiTreeNodeFlags_DefaultOpen))
        {
            float Pos[3] = { Node->Transform.Position.X, Node->Transform.Position.Y, Node->Transform.Position.Z };
            if (ImGui::DragFloat3("位置 (cm)", Pos, 2.5f))
            {
                Node->Transform.Position = FVector(Pos[0], Pos[1], Pos[2]);
            }
            float Rot[3] = { Node->Transform.Rotation.Pitch, Node->Transform.Rotation.Yaw, Node->Transform.Rotation.Roll };
            if (ImGui::DragFloat3("旋转 (°)", Rot, 0.5f, -180.0f, 180.0f))
            {
                Node->Transform.Rotation = FRotator(std::clamp(Rot[0], -89.0f, 89.0f), Rot[1], Rot[2]);
            }
            if (Node->Type == ESceneNodeType::StaticMesh ||
                Node->Type == ESceneNodeType::Folder ||
                Node->Type == ESceneNodeType::ParticleEmitter ||
                Node->Type == ESceneNodeType::Billboard ||
                Node->Type == ESceneNodeType::Decal ||
                Node->Type == ESceneNodeType::TranslucentMesh ||
                Node->Type == ESceneNodeType::SkeletalMesh ||
                Node->Type == ESceneNodeType::Vegetation)
            {
                float Scl[3] = { Node->Transform.Scale.X, Node->Transform.Scale.Y, Node->Transform.Scale.Z };
                if (ImGui::DragFloat3("缩放", Scl, 0.02f, 0.01f, 100.0f))
                {
                    Node->Transform.Scale = FVector(std::max(0.01f, Scl[0]), std::max(0.01f, Scl[1]), std::max(0.01f, Scl[2]));
                }
            }
            if (Node->ParentId != 0)
            {
                const FVector WP = WorldPosOfNode(*Node);
                ImGui::TextDisabled("世界坐标: (%.1f, %.1f, %.1f)", WP.X, WP.Y, WP.Z);
            }
            ImGui::TextDisabled("提示: 主视口 W/E/R 切换 Gizmo 模式");
            if (ImGui::SmallButton("◆ 在当前时间插入关键帧"))
            {
                if (FTransformTrack* Tr = World.AnimationSequence.FindOrAddTrack(Node->Id, Node->Name))
                {
                    Tr->AddOrUpdateKeyframe(World.AnimationSequence.CurrentTime, Node->Transform, EKeyInterpMode::SmoothStep);
                }
            }
        }
    }

    // Type-specific component inspector (ONLY shows properties relevant to selected node!)
    if (Node->Type == ESceneNodeType::DirectionalLight)
    {
        if (ImGui::CollapsingHeader("方向光属性", ImGuiTreeNodeFlags_DefaultOpen))
        {
            float Col[3] = { Node->LightColor.X, Node->LightColor.Y, Node->LightColor.Z };
            if (ImGui::ColorEdit3("颜色", Col))
            {
                Node->LightColor = FVector(Col[0], Col[1], Col[2]);
            }
            ImGui::SliderFloat("强度", &Node->LightIntensity, 0.0f, 20.0f);
            ImGui::Checkbox("投射阴影 (CSM)", &Node->bCastShadow);
            const FVector Dir = Node->WorldMatrix.TransformVector(FVector::ForwardVector()).GetSafeNormal();
            ImGui::TextDisabled("光线方向: (%.2f, %.2f, %.2f)", Dir.X, Dir.Y, Dir.Z);
            if (World.PrimarySunNodeId != Node->Id)
            {
                ImGui::TextColored(ImVec4(0.95f, 0.78f, 0.35f, 1.0f), "注: 当前主方向光槽位仅驱动首盏启用方向光。");
            }
        }
    }
    else if (Node->Type == ESceneNodeType::PointLight)
    {
        if (ImGui::CollapsingHeader("点光源属性", ImGuiTreeNodeFlags_DefaultOpen))
        {
            float Col[3] = { Node->LightColor.X, Node->LightColor.Y, Node->LightColor.Z };
            if (ImGui::ColorEdit3("颜色", Col))
            {
                Node->LightColor = FVector(Col[0], Col[1], Col[2]);
            }
            ImGui::SliderFloat("强度", &Node->LightIntensity, 0.0f, 25.0f);
            ImGui::SliderFloat("影响半径 (cm)", &Node->LightRadius, 20.0f, 2500.0f);
            ImGui::Checkbox("投射阴影 (360°)", &Node->bCastShadow);
            if (const FTransformTrack* Track = World.AnimationSequence.FindTrack(Node->Id))
            {
                ImGui::TextColored(ImVec4(0.38f, 0.90f, 0.72f, 1.0f),
                    "动画轨道: %zu 个关键帧 (见动画序列面板)", Track->Keyframes.size());
            }
            else
            {
                ImGui::TextDisabled("无动画轨道");
            }

            // Report live local shadow atlas slot usage
            uint32 ActiveShadowLights = 0;
            int32 MySlot = -1;
            for (const auto& Other : World.Nodes)
            {
                if (Other && Other->Type == ESceneNodeType::PointLight && Other->bEnabled && Other->bCastShadow && Other->LightIntensity > 0.0f)
                {
                    if (Other->Id == Node->Id) MySlot = static_cast<int32>(ActiveShadowLights);
                    ++ActiveShadowLights;
                }
            }
            if (Node->bCastShadow)
            {
                if (MySlot >= 0 && MySlot < static_cast<int32>(FCascadedShadowPass::MaxPointShadowLights))
                    ImGui::TextColored(ImVec4(0.35f, 0.92f, 0.55f, 1.0f), "阴影槽位: #%d / %u (已启用)", MySlot, FCascadedShadowPass::MaxPointShadowLights);
                else
                    ImGui::TextColored(ImVec4(1.0f, 0.45f, 0.35f, 1.0f), "超出同时阴影上限 (%u 盏)", FCascadedShadowPass::MaxPointShadowLights);
            }
            else
            {
                ImGui::TextDisabled("当前阴影点光源: %u / %u", std::min(ActiveShadowLights, FCascadedShadowPass::MaxPointShadowLights), FCascadedShadowPass::MaxPointShadowLights);
            }
        }
    }
    else if (Node->Type == ESceneNodeType::StaticMesh)
    {
        if (ImGui::CollapsingHeader("静态网格体属性", ImGuiTreeNodeFlags_DefaultOpen))
        {
            ImGui::Checkbox("投射阴影", &Node->bCastShadow);
            if (Node->PrimitiveIndex >= 0 && static_cast<size_t>(Node->PrimitiveIndex) < World.Scene.Primitives.size())
            {
                const auto& P = World.Scene.Primitives[static_cast<size_t>(Node->PrimitiveIndex)];
                if (P && P->Mesh)
                {
                    const auto& RD = P->Mesh->RenderData;
                    ImGui::TextDisabled("资产名: %s", P->Mesh->Name.c_str());
                    ImGui::TextDisabled("LOD 数: %zu | 材质数: %zu", RD.LODs.size(), RD.Materials.size());
                    if (!RD.LODs.empty())
                    {
                        ImGui::TextDisabled("顶点: %zu | Meshlets: %zu", RD.LODs[0].Vertices.size(), RD.LODs[0].Meshlets.size());
                    }
                }
            }
        }
    }
    else if (Node->Type == ESceneNodeType::Camera)
    {
        if (ImGui::CollapsingHeader("摄像机参数", ImGuiTreeNodeFlags_DefaultOpen))
        {
            ImGui::SliderFloat("FOV (°)", &World.Camera.FovDeg, 25.0f, 95.0f);
            ImGui::DragFloat("NearZ (cm)", &World.Camera.NearZ, 1.0f, 1.0f, 200.0f);
            ImGui::DragFloat("FarZ (cm)", &World.Camera.FarZ, 50.0f, 500.0f, 100000.0f);
            if (ImGui::Button(LOCTEXT("Details_ResetCam", "重置相机视角").ToString().c_str()))
            {
                World.ResetCameraToDefault();
            }
        }
    }
    else if (Node->Type == ESceneNodeType::PostProcessAndGI || Node->Type == ESceneNodeType::SkyAtmosphere)
    {
        ImGui::TextWrapped("渲染阶段参数已整合至本面板顶部的【渲染阶段】页，请在特效图编辑器中点击对应阶段进行配置。");
    }
    else if (Node->Type == ESceneNodeType::ParticleEmitter)
    {
        if (ImGui::CollapsingHeader("粒子发射器属性", ImGuiTreeNodeFlags_DefaultOpen))
        {
            float Ext[3] = { Node->ParticleSpawnExtent.X, Node->ParticleSpawnExtent.Y, Node->ParticleSpawnExtent.Z };
            if (ImGui::DragFloat3("发射范围 (cm)", Ext, 5.0f, 10.0f, 5000.0f))
            {
                Node->ParticleSpawnExtent = FVector(Ext[0], Ext[1], Ext[2]);
            }
            int PartCount = static_cast<int>(Node->ParticleCount);
            if (ImGui::SliderInt("活跃粒子数", &PartCount, 0, static_cast<int>(FParticleAndBillboardPass::MaxParticles)))
            {
                Node->ParticleCount = static_cast<uint32>(PartCount);
            }
            ImGui::SliderFloat("发光强度", &Node->ParticleEmission, 0.0f, 6.0f);
            ImGui::SliderFloat("粒子尺寸倍率", &Node->ParticleSizeScale, 0.2f, 4.0f);
            ImGui::SliderFloat("模拟速度", &Node->ParticleSimSpeed, 0.0f, 4.0f);
            ImGui::SliderFloat("软粒子淡出 (cm)", &Node->ParticleSoftFadeCm, 2.0f, 150.0f);
            float ColA[3] = { Node->ParticleColorA.X, Node->ParticleColorA.Y, Node->ParticleColorA.Z };
            if (ImGui::ColorEdit3("主颜色 (火烬)", ColA))
                Node->ParticleColorA = FVector(ColA[0], ColA[1], ColA[2]);
            float ColB[3] = { Node->ParticleColorB.X, Node->ParticleColorB.Y, Node->ParticleColorB.Z };
            if (ImGui::ColorEdit3("辅颜色 (浮尘)", ColB))
                Node->ParticleColorB = FVector(ColB[0], ColB[1], ColB[2]);
        }
    }
    else if (Node->Type == ESceneNodeType::Billboard)
    {
        if (ImGui::CollapsingHeader("公告牌属性", ImGuiTreeNodeFlags_DefaultOpen))
        {
            int StyleIdx = static_cast<int>(Node->BillboardStyle);
            const char* StyleItems[] = { "柔和光晕 (SoftGlow)", "光环信标 (RingBeacon)", "星芒辉光 (StarFlare)" };
            if (ImGui::Combo("样式", &StyleIdx, StyleItems, 3))
            {
                Node->BillboardStyle = static_cast<EBillboardStyle>(StyleIdx);
            }
            float Col[3] = { Node->BillboardColor.X, Node->BillboardColor.Y, Node->BillboardColor.Z };
            if (ImGui::ColorEdit3("颜色", Col))
                Node->BillboardColor = FVector(Col[0], Col[1], Col[2]);
            ImGui::SliderFloat("发光强度", &Node->BillboardIntensity, 0.0f, 8.0f);
            float SizeXY[2] = { Node->BillboardSize.X, Node->BillboardSize.Y };
            if (ImGui::DragFloat2("尺寸 (宽/高 cm)", SizeXY, 1.0f, 4.0f, 1000.0f))
            {
                Node->BillboardSize = FVector2D(SizeXY[0], SizeXY[1]);
            }
            ImGui::SliderFloat("软淡出 (cm)", &Node->BillboardSoftFadeCm, 1.0f, 150.0f);
        }
    }
    else if (Node->Type == ESceneNodeType::Decal)
    {
        if (ImGui::CollapsingHeader("延迟贴花属性", ImGuiTreeNodeFlags_DefaultOpen))
        {
            int StyleIdx = static_cast<int>(Node->DecalStyle);
            const char* StyleItems[] = { "纹章圆环 (EmblemRing)", "焦痕 (ScorchCrater)", "科技网格 (TechGrid)", "潮湿水渍 (WetPuddle)" };
            if (ImGui::Combo("样式", &StyleIdx, StyleItems, 4))
            {
                Node->DecalStyle = static_cast<EDecalStyle>(StyleIdx);
            }
            int BlendIdx = static_cast<int>(Node->DecalBlendMode);
            const char* BlendItems[] = { "半透明混合 (Translucent)", "污渍正片叠底 (Stain)", "仅法线 (NormalOnly)", "自发光 (Emissive)" };
            if (ImGui::Combo("混合模式", &BlendIdx, BlendItems, 4))
            {
                Node->DecalBlendMode = static_cast<EDecalBlendMode>(BlendIdx);
            }
            ImGui::DragInt("排序权重", &Node->DecalSortOrder, 1.0f, -100, 100);
            float Ext[3] = { Node->DecalHalfExtents.X, Node->DecalHalfExtents.Y, Node->DecalHalfExtents.Z };
            if (ImGui::DragFloat3("投射半尺寸 (cm)", Ext, 2.5f, 5.0f, 2000.0f))
            {
                Node->DecalHalfExtents = FVector(Ext[0], Ext[1], Ext[2]);
            }
            float Col[3] = { Node->DecalColor.X, Node->DecalColor.Y, Node->DecalColor.Z };
            if (ImGui::ColorEdit3("颜色", Col))
                Node->DecalColor = FVector(Col[0], Col[1], Col[2]);
            ImGui::SliderFloat("不透明度", &Node->DecalOpacity, 0.0f, 1.0f);
            ImGui::SliderFloat("粗糙度", &Node->DecalRoughness, 0.04f, 1.0f);
            ImGui::SliderFloat("金属度", &Node->DecalMetallic, 0.0f, 1.0f);
        }
    }
    else if (Node->Type == ESceneNodeType::TranslucentMesh)
    {
        if (ImGui::CollapsingHeader("半透明物体属性", ImGuiTreeNodeFlags_DefaultOpen))
        {
            int ShapeIdx = static_cast<int>(Node->TranslucentShape);
            const char* ShapeItems[] = { "水晶球 (CrystalSphere)", "玻璃幕板 (GlassPanel)", "能量块 (EnergyCube)" };
            if (ImGui::Combo("形状", &ShapeIdx, ShapeItems, 3))
            {
                Node->TranslucentShape = static_cast<ETranslucentShape>(ShapeIdx);
            }
            float Col[3] = { Node->TranslucentColor.X, Node->TranslucentColor.Y, Node->TranslucentColor.Z };
            if (ImGui::ColorEdit3("颜色", Col))
                Node->TranslucentColor = FVector(Col[0], Col[1], Col[2]);
            ImGui::SliderFloat("不透明度", &Node->TranslucentOpacity, 0.02f, 0.98f);
            ImGui::SliderFloat("粗糙度", &Node->TranslucentRoughness, 0.04f, 1.0f);
            ImGui::SliderFloat("折射率 (IOR)", &Node->TranslucentIOR, 1.0f, 2.5f);
            ImGui::SliderFloat("自发光强度", &Node->TranslucentEmissive, 0.0f, 4.0f);
        }
    }
    else if (Node->Type == ESceneNodeType::SkeletalMesh)
    {
        if (ImGui::CollapsingHeader("骨骼角色属性", ImGuiTreeNodeFlags_DefaultOpen))
        {
            if (Node->SkelMesh && Node->SkelMesh->HasSkeleton())
            {
                const auto& Clips = Node->SkelMesh->RenderData.Skeleton.Clips;
                ImGui::TextDisabled("资产骨骼: %u 根 | 动画片段: %u 个",
                    Node->SkelMesh->RenderData.Skeleton.GetBoneCount(),
                    Node->SkelMesh->RenderData.Skeleton.GetClipCount());
            }

            int AnimModeIdx = static_cast<int>(Node->SkelAnimMode);
            const char* AnimModeItems[] = { "单片段 (SingleClip)", "动画序列 (Sequencer)", "状态机 (StateMachine)" };
            if (ImGui::Combo("动画驱动模式", &AnimModeIdx, AnimModeItems, 3))
            {
                Node->SkelAnimMode = static_cast<ESkeletalAnimMode>(AnimModeIdx);
            }

            if (Node->SkelAnimMode == ESkeletalAnimMode::SingleClip)
            {
                if (Node->SkelMesh && Node->SkelMesh->HasSkeleton())
                {
                    const auto& Clips = Node->SkelMesh->RenderData.Skeleton.Clips;
                    if (!Clips.empty())
                    {
                        int AssetClipIdx = static_cast<int>(std::min<uint32>(Node->SkelClipIndex, static_cast<uint32>(Clips.size() - 1)));
                        TArray<const char*> ClipNames;
                        for (const auto& C : Clips) ClipNames.push_back(C.Name.c_str());
                        if (ImGui::Combo("资产动画片段", &AssetClipIdx, ClipNames.data(), static_cast<int>(ClipNames.size())))
                        {
                            Node->SkelClipIndex = static_cast<uint32>(AssetClipIdx);
                        }
                    }
                }
                else
                {
                    int ClipIdx = static_cast<int>(Node->SkelAnimClip);
                    const char* ClipItems[] = { "待机呼吸 (IdleBreathing)", "行走摆臂 (WalkCycle)", "挥手致意 (WaveGreeting)" };
                    if (ImGui::Combo("动画片段", &ClipIdx, ClipItems, 3))
                    {
                        Node->SkelAnimClip = static_cast<ESkeletalAnimClip>(ClipIdx);
                    }
                }
                ImGui::SliderFloat("播放速度", &Node->SkelAnimSpeed, 0.0f, 4.0f);
            }
            else if (Node->SkelAnimMode == ESkeletalAnimMode::Sequencer)
            {
                const FSkeletalAnimTrack* SkTr = World.AnimationSequence.FindSkeletalTrack(Node->Id);
                if (SkTr)
                {
                    ImGui::TextColored(ImVec4(0.42f, 0.85f, 1.0f, 1.0f),
                        "由底部“动画序列”驱动 (%zu 个片段)", SkTr->Sections.size());
                }
                else
                {
                    ImGui::TextDisabled("尚未添加骨骼动画轨道");
                    if (ImGui::SmallButton("自动生成骨骼轨道"))
                    {
                        FSkeletalAnimTrack* NewTr = World.AnimationSequence.FindOrAddSkeletalTrack(Node->Id, Node->Name);
                        if (NewTr && Node->SkelMesh && Node->SkelMesh->HasSkeleton())
                        {
                            const uint32 ClipCount = Node->SkelMesh->RenderData.Skeleton.GetClipCount();
                            if (ClipCount >= 3)
                            {
                                NewTr->AddSection({ 0.0f, 3.5f, 0u, 1.0f, true, 0.0f });
                                NewTr->AddSection({ 3.0f, 6.8f, 1u, 1.0f, true, 0.0f });
                                NewTr->AddSection({ 6.3f, 10.0f, 2u, 1.0f, true, 0.0f });
                            }
                            else if (ClipCount > 0)
                            {
                                NewTr->AddSection({ 0.0f, World.AnimationSequence.Duration, 0u, 1.0f, true, 0.0f });
                            }
                        }
                    }
                }
            }
            else // StateMachine
            {
                if (Node->SkelStateMachine.States.empty() && Node->SkelMesh && Node->SkelMesh->HasSkeleton())
                {
                    Node->SkelStateMachine = FAnimStateMachine::CreateDefaultForSkeleton(Node->SkelMesh->RenderData.Skeleton);
                }
                float Speed = Node->SkelStateMachine.GetFloatParam("Speed", 0.0f);
                if (ImGui::SliderFloat("状态机 Speed", &Speed, 0.0f, 400.0f, "%.0f"))
                {
                    Node->SkelStateMachine.SetFloatParam("Speed", Speed);
                }
                ImGui::TextColored(ImVec4(0.35f, 0.92f, 0.62f, 1.0f),
                    "当前状态: %s", Node->SkelStateMachine.GetCurrentStateName());
                if (Node->SkelStateMachine.IsBlending())
                {
                    char Bld[96]{};
                    std::snprintf(Bld, sizeof(Bld), "%s -> %s (%.0f%%)",
                        Node->SkelStateMachine.GetPrevStateName(),
                        Node->SkelStateMachine.GetCurrentStateName(),
                        Node->SkelStateMachine.GetBlendAlpha() * 100.0f);
                    ImGui::ProgressBar(Node->SkelStateMachine.GetBlendAlpha(), ImVec2(-1.0f, 0.0f), Bld);
                }
            }

            float Col[3] = { Node->SkelColor.X, Node->SkelColor.Y, Node->SkelColor.Z };
            if (ImGui::ColorEdit3("基础色", Col))
                Node->SkelColor = FVector(Col[0], Col[1], Col[2]);
            ImGui::SliderFloat("金属度", &Node->SkelMetallic, 0.0f, 1.0f);
            ImGui::SliderFloat("粗糙度", &Node->SkelRoughness, 0.05f, 1.0f);
        }
    }
    else if (Node->Type == ESceneNodeType::Vegetation)
    {
        if (ImGui::CollapsingHeader("植被风场属性", ImGuiTreeNodeFlags_DefaultOpen))
        {
            ImGui::SliderFloat("风力强度 (cm)", &Node->VegWindStrength, 0.0f, 45.0f);
            ImGui::SliderFloat("风速频率", &Node->VegWindSpeed, 0.0f, 6.0f);
            float ColA[3] = { Node->VegBaseColor.X, Node->VegBaseColor.Y, Node->VegBaseColor.Z };
            if (ImGui::ColorEdit3("基部颜色", ColA))
                Node->VegBaseColor = FVector(ColA[0], ColA[1], ColA[2]);
            float ColB[3] = { Node->VegTipColor.X, Node->VegTipColor.Y, Node->VegTipColor.Z };
            if (ImGui::ColorEdit3("叶尖颜色", ColB))
                Node->VegTipColor = FVector(ColB[0], ColB[1], ColB[2]);
            ImGui::SliderFloat("粗糙度", &Node->VegRoughness, 0.05f, 1.0f);
        }
    }
    else if (Node->Type == ESceneNodeType::Folder)
    {
        if (ImGui::CollapsingHeader("分组概览", ImGuiTreeNodeFlags_DefaultOpen))
        {
            ImGui::TextDisabled("子节点数量: %zu", Node->ChildIds.size());
            if (ImGui::Button("在此分组添加点光源 (带阴影)"))
            {
                if (FSceneNode* PL = World.AddPointLightNode(World.Camera.Position + FVector(0.0f, 180.0f, 40.0f), Node->Id, true))
                    InOutSelectedNodeId = PL->Id;
            }
        }
    }

    ImGui::PopItemWidth();
    ImGui::End();
}

// ============================================================================
// SProfilerPanel
// ============================================================================
namespace
{
    ImU32 GetCategoryColor(ESpanCategory Cat, uint8 Alpha = 255)
    {
        switch (Cat)
        {
        case ESpanCategory::InputLogic:          return IM_COL32(0x14, 0xB8, 0xA6, Alpha); // #14B8A6
        case ESpanCategory::SceneSync:           return IM_COL32(0x06, 0xB6, 0xD4, Alpha); // #06B6D4
        case ESpanCategory::EditorUI:            return IM_COL32(0xEC, 0x48, 0x99, Alpha); // #EC4899
        case ESpanCategory::VisibilityCull:      return IM_COL32(0x84, 0xCC, 0x16, Alpha); // #84CC16
        case ESpanCategory::RDGBuildCompile:     return IM_COL32(0x8B, 0x5C, 0xF6, Alpha); // #8B5CF6
        case ESpanCategory::CommandRecordReplay: return IM_COL32(0x3B, 0x82, 0xF6, Alpha); // #3B82F6
        case ESpanCategory::ResourceTransfer:    return IM_COL32(0xF9, 0x73, 0x16, Alpha); // #F97316
        case ESpanCategory::DrawCompute:         return IM_COL32(0x22, 0xC5, 0x5E, Alpha); // #22C55E
        case ESpanCategory::LightingGI:          return IM_COL32(0xF5, 0x9E, 0x0B, Alpha); // #F59E0B
        case ESpanCategory::PostProcess:         return IM_COL32(0xA8, 0x55, 0xF7, Alpha); // #A855F7
        case ESpanCategory::SubmitPresent:       return IM_COL32(0xEA, 0xB3, 0x08, Alpha); // #EAB308
        case ESpanCategory::SyncWait:            return IM_COL32(0xEF, 0x44, 0x44, Alpha); // #EF4444
        default:                                 return IM_COL32(0x64, 0x74, 0x8B, Alpha);
        }
    }

    FString FormatCountCompact(uint64 Value)
    {
        char Buf[32]{};
        if (Value >= 1000000ull)
            std::snprintf(Buf, sizeof(Buf), "%.2fM", static_cast<double>(Value) / 1e6);
        else if (Value >= 1000ull)
            std::snprintf(Buf, sizeof(Buf), "%.1fK", static_cast<double>(Value) / 1e3);
        else
            std::snprintf(Buf, sizeof(Buf), "%llu", static_cast<unsigned long long>(Value));
        return Buf;
    }

    void DrawDashedLineIm(ImDrawList* DL, ImVec2 P0, ImVec2 P1, ImU32 Col, float Thickness = 1.0f, float Dash = 5.0f, float Gap = 4.0f)
    {
        const float Dx = P1.x - P0.x;
        const float Dy = P1.y - P0.y;
        const float Dist = std::sqrt(Dx * Dx + Dy * Dy);
        if (Dist < 1.0f) return;
        const float Ux = Dx / Dist;
        const float Uy = Dy / Dist;
        for (float t = 0.0f; t < Dist; t += Dash + Gap)
        {
            const float tEnd = std::min(t + Dash, Dist);
            DL->AddLine(
                ImVec2(P0.x + Ux * t, P0.y + Uy * t),
                ImVec2(P0.x + Ux * tEnd, P0.y + Uy * tEnd),
                Col, Thickness);
        }
    }

    void DrawHatchedBox(ImDrawList* DL, ImVec2 MinP, ImVec2 MaxP, ImU32 FillCol, ImU32 StripeCol, ImU32 OutlineCol)
    {
        DL->AddRectFilled(MinP, MaxP, FillCol, 2.0f);
        DL->PushClipRect(MinP, MaxP, true);
        const float H = MaxP.y - MinP.y;
        for (float x = MinP.x - H; x < MaxP.x + H; x += 8.0f)
        {
            DL->AddLine(ImVec2(x, MaxP.y), ImVec2(x + H, MinP.y), StripeCol, 1.5f);
        }
        DL->PopClipRect();
        DL->AddRect(MinP, MaxP, OutlineCol, 2.0f, 0, 1.0f);
    }

    const char* FormatFrameTag(uint64 FrameIdx, uint64 /*LatestIdx*/, char* Buf, size_t BufSz)
    {
        std::snprintf(Buf, BufSz, "#%llu", static_cast<unsigned long long>(FrameIdx));
        return Buf;
    }
}

void SProfilerPanel::DrawThreeThreadTimelineTab(const FSceneGeometryStats& SceneStats)
{
    TArray<FFrameTimelineSnapshot> LiveFrames;
    FPipelineSummaryMetrics LiveSummary{};
    if (!bPaused)
    {
        FThreadTimelineProfiler::Get().CaptureRecentFrames(8, LiveFrames, LiveSummary);
        FrozenFrames = LiveFrames;
        FrozenSummary = LiveSummary;
    }
    const TArray<FFrameTimelineSnapshot>& Frames = FrozenFrames;
    const FPipelineSummaryMetrics& Summary = FrozenSummary;

    // 1. Top KPI row: Scene Geometry Stats (left) + Pipeline Time-Hiding Summary (right), 2 clean lines per column
    if (ImGui::BeginTable("##PipelineKPITable", 2, ImGuiTableFlags_SizingStretchProp | ImGuiTableFlags_BordersInnerV))
    {
        ImGui::TableSetupColumn("Geo", ImGuiTableColumnFlags_WidthStretch, 0.42f);
        ImGui::TableSetupColumn("Pipe", ImGuiTableColumnFlags_WidthStretch, 0.58f);
        ImGui::TableNextRow();

        ImGui::TableSetColumnIndex(0);
        ImGui::TextDisabled("当前场景几何统计 (Scene Geometry Stats)");
        ImGui::Text("面片: %s (可见 %s) | 顶点: %s (去重 %s)",
            FormatCountCompact(SceneStats.TotalTriangles).c_str(),
            FormatCountCompact(SceneStats.VisibleTriangles).c_str(),
            FormatCountCompact(SceneStats.TotalVertices).c_str(),
            FormatCountCompact(SceneStats.UniqueMeshVertices).c_str());
        if (SceneStats.bHasGpuCullStats && SceneStats.TotalClusters > 0)
        {
            const float CullPct = (static_cast<float>(SceneStats.CulledClusters) / static_cast<float>(SceneStats.TotalClusters)) * 100.0f;
            ImGui::Text("实例: %u/%u | Clusters(GPU): %u/%u (剔除 %u, %.1f%%)",
                SceneStats.VisibleInstances, SceneStats.TotalInstances,
                SceneStats.VisibleClusters, SceneStats.TotalClusters,
                SceneStats.CulledClusters, CullPct);
        }
        else
        {
            ImGui::Text("实例: %u/%u | Meshlets: %s/%s",
                SceneStats.VisibleInstances, SceneStats.TotalInstances,
                FormatCountCompact(SceneStats.VisibleMeshlets).c_str(),
                FormatCountCompact(SceneStats.TotalMeshlets).c_str());
        }

        ImGui::TableSetColumnIndex(1);
        ImGui::TextDisabled("三线程流水线时间掩盖统计 (Pipeline Time-Hiding)");
        ImGui::Text("全链路串行: %.2f ms (GT %.2f + RT %.2f + RHI %.2f + GPU %.2f) | 帧周期: %.2f ms (%.1f FPS)",
            Summary.SerialSumMs, Summary.AvgGTMs, Summary.AvgRTMs, Summary.AvgRHIMs, Summary.AvgGPUMs,
            Summary.ActualFrameMs, Summary.ActualFrameMs > 0.01f ? (1000.0f / Summary.ActualFrameMs) : 0.0f);
        ImGui::TextColored(ImVec4(0.13f, 0.77f, 0.37f, 1.0f),
            "掩盖耗时: -%.2f ms (%.1f%%) | 并行加速比: %.2fx",
            Summary.HiddenMs, Summary.HiddenRatioPct, Summary.Speedup);
        ImGui::SameLine();
        const char* BottleneckLabel =
            Summary.BottleneckLane == EThreadLane::GameThread   ? "GT Bound" :
            Summary.BottleneckLane == EThreadLane::RenderThread ? "RT Bound" :
            Summary.BottleneckLane == EThreadLane::RHIThread    ? "RHI Bound" : "GPU Bound";
        ImGui::TextColored(ImVec4(0.96f, 0.62f, 0.04f, 1.0f), "  [%s]", BottleneckLabel);
        ImGui::EndTable();
    }

    ImGui::Separator();

    // Compute a compact 3-frame wall-clock concurrent window [T0Us, TMaxUs] anchored on the
    // latest RHI-completed frame while drawing ALL overlapping frames (including concurrent GT/RT).
    size_t LastCompleteIdx = Frames.empty() ? 0 : (Frames.size() - 1);
    for (size_t i = Frames.size(); i > 0; --i)
    {
        bool bHasRHI = false;
        for (const auto& S : Frames[i - 1].Spans)
        {
            if (S.Lane == EThreadLane::RHIThread && S.Depth == 0)
            {
                bHasRHI = true;
                break;
            }
        }
        if (bHasRHI)
        {
            LastCompleteIdx = i - 1;
            break;
        }
    }

    uint64 LatestFrameIdx = Frames.empty() ? 0 : Frames[LastCompleteIdx].FrameIndex;
    uint64 AnchorEndUs = 0;
    if (!Frames.empty())
    {
        const FFrameTimelineSnapshot& AnchorF = Frames[LastCompleteIdx];
        for (const auto& S : AnchorF.Spans)
        {
            if (S.Lane == EThreadLane::RHIThread || S.Lane == EThreadLane::GPUQueue)
            {
                if (S.EndUs > AnchorEndUs) AnchorEndUs = S.EndUs;
            }
        }
        if (AnchorEndUs == 0)
        {
            for (const auto& S : AnchorF.Spans)
                if (S.EndUs > AnchorEndUs) AnchorEndUs = S.EndUs;
        }
    }
    const double TargetThreeFrameMs = (Summary.ActualFrameMs > 0.2f)
        ? static_cast<double>(Summary.ActualFrameMs) * 3.0
        : 10.0;
    const uint64 ThreeFrameUs = static_cast<uint64>(std::max(1000.0, TargetThreeFrameMs * 1000.0));
    const uint64 TMaxUs = AnchorEndUs;
    const uint64 T0Us = (TMaxUs > ThreeFrameUs) ? (TMaxUs - ThreeFrameUs) : 0;
    const double WindowSpanMs = std::max(1.0, static_cast<double>(TMaxUs - T0Us) * 0.001);

    // 2. Toolbar
    if (ImGui::SmallButton(bPaused ? "[>] 恢复录制" : "[||] 暂停"))
        bPaused = !bPaused;
    ImGui::SameLine();
    ImGui::TextDisabled("时间窗: %.2f ms (三帧跨度)", WindowSpanMs);
    ImGui::SameLine();
    ImGui::Checkbox("交接连线", &bShowHandoffArrows);
    ImGui::SameLine();
    ImGui::Checkbox("帧边框", &bShowFrameBorders);
    ImGui::SameLine();
    ImGui::TextColored(ImVec4(0.13f, 0.83f, 0.93f, 1.0f), "  |  Ctrl+悬停查看详情并锁定同帧链路");

    // 3. Substage color legend (auto-wraps cleanly)
    ImDrawList* DL = ImGui::GetWindowDrawList();
    for (uint8 i = 0; i < static_cast<uint8>(ESpanCategory::Count); ++i)
    {
        const auto Cat = static_cast<ESpanCategory>(i);
        const ImVec2 P = ImGui::GetCursorScreenPos();
        if (Cat == ESpanCategory::SyncWait)
            DrawHatchedBox(DL, ImVec2(P.x, P.y + 3.0f), ImVec2(P.x + 11.0f, P.y + 14.0f),
                IM_COL32(239, 68, 68, 70), IM_COL32(239, 68, 68, 220), IM_COL32(239, 68, 68, 255));
        else
            DL->AddRectFilled(ImVec2(P.x, P.y + 3.0f), ImVec2(P.x + 11.0f, P.y + 14.0f), GetCategoryColor(Cat), 2.0f);
        ImGui::Dummy(ImVec2(14.0f, 16.0f));
        ImGui::SameLine(0.0f, 2.0f);
        ImGui::TextUnformatted(FThreadTimelineProfiler::GetCategoryName(Cat));
        if (i + 1 < static_cast<uint8>(ESpanCategory::Count))
        {
            const float NextRight = ImGui::GetItemRectMax().x + 95.0f;
            const float WinRight = ImGui::GetWindowPos().x + ImGui::GetWindowContentRegionMax().x;
            if (NextRight < WinRight)
                ImGui::SameLine(0.0f, 10.0f);
        }
    }

    // 4. 4-Lane Gantt Canvas (reserve room below for per-stage duration breakdown strip)
    const ImVec2 Avail = ImGui::GetContentRegionAvail();
    constexpr float BreakdownStripH = 74.0f;
    const float CanvasH = std::max(165.0f, Avail.y - BreakdownStripH - 6.0f);
    const float CanvasW = std::max(400.0f, Avail.x);
    const ImVec2 CanvasPos = ImGui::GetCursorScreenPos();
    const ImVec2 CanvasEnd(CanvasPos.x + CanvasW, CanvasPos.y + CanvasH);
    ImGui::InvisibleButton("##TimelineCanvas", ImVec2(CanvasW, CanvasH));

    DL->AddRectFilled(CanvasPos, CanvasEnd, IM_COL32(24, 26, 31, 255), 4.0f);
    DL->AddRect(CanvasPos, CanvasEnd, IM_COL32(50, 54, 64, 255), 4.0f);

    if (Frames.empty())
    {
        DL->AddText(ImVec2(CanvasPos.x + 20.0f, CanvasPos.y + CanvasH * 0.45f),
            IM_COL32(138, 144, 160, 255), "正在采集三线程流水线数据...");
        return;
    }

    constexpr float LeftLabelW = 148.0f;
    constexpr float RulerH = 24.0f;
    const float PlotX0 = CanvasPos.x + LeftLabelW;
    const float PlotX1 = CanvasEnd.x - 10.0f;
    const float PlotW = std::max(100.0f, PlotX1 - PlotX0);
    const float LaneAreaY0 = CanvasPos.y + RulerH + 2.0f;
    const float LaneH = (CanvasEnd.y - LaneAreaY0 - 4.0f) * 0.25f;

    auto MsToX = [&](double Ms) -> float
    {
        return PlotX0 + static_cast<float>(Ms / WindowSpanMs) * PlotW;
    };

    // Ruler with dynamic tick spacing (~6-10 ticks across WindowSpanMs)
    DL->AddLine(ImVec2(CanvasPos.x, CanvasPos.y + RulerH), ImVec2(CanvasEnd.x, CanvasPos.y + RulerH), IM_COL32(50, 54, 64, 255));
    DL->AddLine(ImVec2(PlotX0, CanvasPos.y), ImVec2(PlotX0, CanvasEnd.y), IM_COL32(50, 54, 64, 255));
    DL->AddText(ImVec2(CanvasPos.x + 10.0f, CanvasPos.y + 4.0f), IM_COL32(138, 144, 160, 255), "线程 / 队列泳道");

    const double TickSteps[] = { 0.5, 1.0, 2.0, 4.0, 5.0, 10.0, 20.0, 50.0 };
    double StepMs = 2.0;
    for (double Cand : TickSteps)
    {
        if (WindowSpanMs / Cand <= 10.0)
        {
            StepMs = Cand;
            break;
        }
    }
    for (double m = 0.0; m <= WindowSpanMs + 1e-6; m += StepMs)
    {
        const float X = MsToX(m);
        if (X > PlotX1) break;
        DL->AddLine(ImVec2(X, CanvasPos.y + RulerH), ImVec2(X, CanvasEnd.y), IM_COL32(42, 46, 56, 255));
        char Buf[16]{};
        if (StepMs < 1.0) std::snprintf(Buf, sizeof(Buf), "%.1fms", m);
        else std::snprintf(Buf, sizeof(Buf), "%.0fms", m);
        DL->AddText(ImVec2(X + 3.0f, CanvasPos.y + 4.0f), IM_COL32(138, 144, 160, 255), Buf);
    }

    // Budget dashed lines (8.33ms & 16.67ms)
    if (8.33 <= WindowSpanMs)
    {
        const float Bx = MsToX(8.33);
        DrawDashedLineIm(DL, ImVec2(Bx, CanvasPos.y + RulerH), ImVec2(Bx, CanvasEnd.y), IM_COL32(34, 197, 94, 175), 1.5f);
        DL->AddText(ImVec2(Bx + 4.0f, CanvasEnd.y - 16.0f), IM_COL32(34, 197, 94, 210), "8.33ms (120Hz)");
    }
    if (16.67 <= WindowSpanMs)
    {
        const float Bx = MsToX(16.67);
        DrawDashedLineIm(DL, ImVec2(Bx, CanvasPos.y + RulerH), ImVec2(Bx, CanvasEnd.y), IM_COL32(245, 158, 11, 175), 1.5f);
        DL->AddText(ImVec2(Bx + 4.0f, CanvasEnd.y - 16.0f), IM_COL32(245, 158, 11, 210), "16.67ms (60Hz)");
    }

    // Lane dividers & labels
    for (int L = 0; L < 4; ++L)
    {
        const float Ly = LaneAreaY0 + L * LaneH;
        if (L > 0)
            DL->AddLine(ImVec2(CanvasPos.x, Ly), ImVec2(CanvasEnd.x, Ly), IM_COL32(40, 44, 53, 255));
        DL->AddText(ImVec2(CanvasPos.x + 10.0f, Ly + LaneH * 0.5f - 8.0f),
            IM_COL32(216, 220, 228, 255), FThreadTimelineProfiler::GetLaneName(static_cast<EThreadLane>(L)));
    }

    // Detect hovered substage before drawing so Ctrl+Hover can highlight matching frame across all lanes
    const ImVec2 MousePos = ImGui::GetMousePos();
    const bool bCtrlDown = ImGui::GetIO().KeyCtrl;
    const FThreadSpanEvent* HoveredSpan = nullptr;
    uint64 HoveredFrameIdx = UINT64_MAX;
    double HoveredThreadTotalMs = 0.0;

    auto GetBarRect = [&](const FThreadSpanEvent& Ev, ImVec2& OutMin, ImVec2& OutMax) -> bool
    {
        if (Ev.EndUs < T0Us || Ev.StartUs > TMaxUs) return false;
        const double SMs = (Ev.StartUs >= T0Us) ? static_cast<double>(Ev.StartUs - T0Us) * 0.001 : -static_cast<double>(T0Us - Ev.StartUs) * 0.001;
        const double EMs = (Ev.EndUs >= T0Us) ? static_cast<double>(Ev.EndUs - T0Us) * 0.001 : -static_cast<double>(T0Us - Ev.EndUs) * 0.001;
        if (EMs < 0.0 || SMs > WindowSpanMs) return false;
        const float X0 = std::max(PlotX0, MsToX(SMs));
        const float X1 = std::min(PlotX1, std::max(X0 + 2.0f, MsToX(EMs)));
        const int L = static_cast<int>(Ev.Lane);
        const float Ly = LaneAreaY0 + L * LaneH;
        const float BarH = std::max(16.0f, LaneH - 18.0f);
        const float Y0 = Ly + (LaneH - BarH) * 0.5f + 4.0f;
        OutMin = ImVec2(X0, Y0);
        OutMax = ImVec2(X1, Y0 + BarH);
        return true;
    };

    // Hit-test Depth==1 spans
    for (const auto& F : Frames)
    {
        for (const auto& S : F.Spans)
        {
            if (S.Depth != 1) continue;
            ImVec2 Mn, Mx;
            if (!GetBarRect(S, Mn, Mx)) continue;
            if (MousePos.x >= Mn.x && MousePos.x <= Mx.x && MousePos.y >= Mn.y && MousePos.y <= Mx.y)
            {
                HoveredSpan = &S;
                HoveredFrameIdx = F.FrameIndex;
            }
        }
    }

    if (HoveredSpan)
    {
        for (const auto& F : Frames)
        {
            if (F.FrameIndex != HoveredFrameIdx) continue;
            for (const auto& S : F.Spans)
            {
                if (S.Lane == HoveredSpan->Lane && S.Depth == 0)
                    HoveredThreadTotalMs = S.GetDurationMs();
            }
            if (HoveredThreadTotalMs <= 0.001)
            {
                for (const auto& S : F.Spans)
                    if (S.Lane == HoveredSpan->Lane && S.Depth == 1 && S.Category != ESpanCategory::SyncWait)
                        HoveredThreadTotalMs += S.GetDurationMs();
            }
        }
    }

    const bool bLockHighlight = bCtrlDown && (HoveredSpan != nullptr);

    // Draw 3-frame parallel overlap highlight band (where GT, RT, RHI active intervals all overlap)
    struct FInterval { double S, E; };
    auto CollectLaneIntervals = [&](EThreadLane Lane) -> TArray<FInterval>
    {
        TArray<FInterval> Out;
        for (const auto& F : Frames)
        {
            for (const auto& S : F.Spans)
            {
                if (S.Lane == Lane && S.Depth == 0 && S.EndUs > S.StartUs)
                {
                    Out.push_back({ static_cast<double>(S.StartUs - T0Us) * 0.001,
                                    static_cast<double>(S.EndUs - T0Us) * 0.001 });
                }
            }
        }
        return Out;
    };
    const auto GTInts = CollectLaneIntervals(EThreadLane::GameThread);
    const auto RTInts = CollectLaneIntervals(EThreadLane::RenderThread);
    const auto RHIInts = CollectLaneIntervals(EThreadLane::RHIThread);
    for (const auto& g : GTInts)
    {
        for (const auto& r : RTInts)
        {
            const double OS = std::max(g.S, r.S);
            const double OE = std::min(g.E, r.E);
            if (OE <= OS) continue;
            for (const auto& h : RHIInts)
            {
                const double OS3 = std::max(OS, h.S);
                const double OE3 = std::min(OE, h.E);
                if (OE3 <= OS3) continue;
                const float BX0 = std::max(PlotX0, MsToX(OS3));
                const float BX1 = std::min(PlotX1, MsToX(OE3));
                if (BX1 > BX0 + 2.0f)
                {
                    DL->AddRectFilled(ImVec2(BX0, LaneAreaY0), ImVec2(BX1, CanvasEnd.y - 1.0f),
                        IM_COL32(34, 211, 238, 28));
                }
            }
        }
    }

    // Track outer frame anchors for handoff arrows
    struct FAnchor { bool bValid = false; ImVec2 MinP, MaxP; };
    TArray<std::array<FAnchor, 4>> FrameAnchors(Frames.size());

    // Draw substage segments (Depth==1) clipped to plot area
    DL->PushClipRect(ImVec2(PlotX0, LaneAreaY0), ImVec2(PlotX1, CanvasEnd.y), true);
    for (size_t Fi = 0; Fi < Frames.size(); ++Fi)
    {
        const auto& F = Frames[Fi];
        const bool bDim = bLockHighlight && (F.FrameIndex != HoveredFrameIdx);
        const uint8 Alpha = bDim ? 85 : 235;

        for (const auto& S : F.Spans)
        {
            if (S.Depth != 1) continue;
            ImVec2 Mn, Mx;
            if (!GetBarRect(S, Mn, Mx)) continue;

            if (S.Category == ESpanCategory::SyncWait)
            {
                DrawHatchedBox(DL, Mn, Mx,
                    IM_COL32(239, 68, 68, bDim ? 25 : 65),
                    IM_COL32(239, 68, 68, bDim ? 70 : 195),
                    IM_COL32(239, 68, 68, bDim ? 80 : 210));
            }
            else
            {
                DL->AddRectFilled(Mn, Mx, GetCategoryColor(S.Category, Alpha));
                DL->AddLine(ImVec2(Mx.x, Mn.y), ImVec2(Mx.x, Mx.y), IM_COL32(20, 22, 26, 200));
            }

            if (HoveredSpan == &S)
            {
                DL->AddRect(Mn, Mx, IM_COL32(255, 255, 255, 255), 1.0f, 0, 2.0f);
            }

            const ImVec2 TxtSz = ImGui::CalcTextSize(S.Name);
            if ((Mx.x - Mn.x) >= TxtSz.x + 8.0f)
            {
                DL->AddText(
                    ImVec2(Mn.x + ((Mx.x - Mn.x) - TxtSz.x) * 0.5f, Mn.y + ((Mx.y - Mn.y) - TxtSz.y) * 0.5f),
                    bDim ? IM_COL32(203, 213, 225, 130) : IM_COL32(255, 255, 255, 245),
                    S.Name);
            }
        }

        // Outer frame borders & tags (Depth==0)
        for (const auto& S : F.Spans)
        {
            if (S.Depth != 0) continue;
            ImVec2 Mn, Mx;
            if (!GetBarRect(S, Mn, Mx)) continue;
            FrameAnchors[Fi][static_cast<size_t>(S.Lane)] = { true, Mn, Mx };

            if (bShowFrameBorders)
            {
                const ImU32 BrdCol = (bLockHighlight && F.FrameIndex == HoveredFrameIdx)
                    ? IM_COL32(34, 211, 238, 255)
                    : (bDim ? IM_COL32(148, 163, 184, 80) : IM_COL32(255, 255, 255, 210));
                DL->AddRect(Mn, Mx, BrdCol, 3.0f, 0, (bLockHighlight && F.FrameIndex == HoveredFrameIdx) ? 2.0f : 1.0f);
            }

            char TagBuf[16]{};
            char Label[64]{};
            std::snprintf(Label, sizeof(Label), "帧 %s (%.2fms)",
                FormatFrameTag(F.FrameIndex, LatestFrameIdx, TagBuf, sizeof(TagBuf)), S.GetDurationMs());
            DL->AddText(ImVec2(Mn.x + 2.0f, Mn.y - 14.0f),
                bDim ? IM_COL32(148, 163, 184, 120) : IM_COL32(226, 232, 240, 245), Label);
        }
    }

    // Handoff arrows (GT -> RT -> RHI -> GPU) for each frame
    if (bShowHandoffArrows)
    {
        for (size_t Fi = 0; Fi < Frames.size(); ++Fi)
        {
            const bool bHi = bLockHighlight && (Frames[Fi].FrameIndex == HoveredFrameIdx);
            const bool bDim = bLockHighlight && !bHi;
            const ImU32 ACol = bHi ? IM_COL32(34, 211, 238, 245) : (bDim ? IM_COL32(148, 163, 184, 55) : IM_COL32(148, 163, 184, 165));
            for (size_t L = 0; L < 3; ++L)
            {
                const auto& Src = FrameAnchors[Fi][L];
                const auto& Dst = FrameAnchors[Fi][L + 1];
                if (!Src.bValid || !Dst.bValid) continue;
                DrawDashedLineIm(DL, ImVec2(Src.MaxP.x - 2.0f, Src.MaxP.y), ImVec2(Dst.MinP.x + 2.0f, Dst.MinP.y), ACol, bHi ? 2.0f : 1.0f);
            }
        }
    }
    DL->PopClipRect();

    // Hover Tooltip: normal = single line; Ctrl+Hover = rich detail popup
    if (HoveredSpan)
    {
        char TagBuf[16]{};
        const char* FTag = FormatFrameTag(HoveredFrameIdx, LatestFrameIdx, TagBuf, sizeof(TagBuf));
        const double DurMs = HoveredSpan->GetDurationMs();

        if (!bCtrlDown)
        {
            ImGui::BeginTooltip();
            ImGui::Text("%s: %.3f ms  (按住 Ctrl 查看详情)", HoveredSpan->Name, DurMs);
            ImGui::EndTooltip();
        }
        else
        {
            const double StartMs = (HoveredSpan->StartUs >= T0Us) ? static_cast<double>(HoveredSpan->StartUs - T0Us) * 0.001 : 0.0;
            const double EndMs = (HoveredSpan->EndUs >= T0Us) ? static_cast<double>(HoveredSpan->EndUs - T0Us) * 0.001 : 0.0;
            const double Pct = (HoveredThreadTotalMs > 0.001) ? (DurMs / HoveredThreadTotalMs) * 100.0 : 0.0;

            ImGui::BeginTooltip();
            ImGui::TextColored(ImGui::ColorConvertU32ToFloat4(GetCategoryColor(HoveredSpan->Category)),
                "帧 %s · %s · %s   %.3f ms",
                FTag, FThreadTimelineProfiler::GetLaneName(HoveredSpan->Lane), HoveredSpan->Name, DurMs);
            ImGui::Separator();
            ImGui::TextDisabled("类别: %s  |  开始 %.2f ms -> 结束 %.2f ms  (占本线程 %.1f%%)",
                FThreadTimelineProfiler::GetCategoryName(HoveredSpan->Category), StartMs, EndMs, Pct);

            if (HoveredSpan->PayloadType == ESpanPayloadType::Transfer)
            {
                const auto& T = HoveredSpan->Payload.Transfer;
                ImGui::Text("拷贝次数: %u  |  总字节: %.2f MB", T.CopyCount, static_cast<double>(T.Bytes) / (1024.0 * 1024.0));
                ImGui::Text("纹理数: %u  |  缓冲数: %u  |  Barrier: %u", T.TextureCount, T.BufferCount, T.BarrierCount);
            }
            else if (HoveredSpan->PayloadType == ESpanPayloadType::Draw)
            {
                const auto& D = HoveredSpan->Payload.Draw;
                ImGui::Text("DrawCalls: %u  |  Dispatches: %u  |  PSO 切换: %u", D.DrawCalls, D.Dispatches, D.PsoSwitches);
                ImGui::Text("提交三角形数: %s", FormatCountCompact(D.Triangles).c_str());
            }
            else if (HoveredSpan->PayloadType == ESpanPayloadType::RDG)
            {
                const auto& R = HoveredSpan->Payload.RDG;
                ImGui::Text("活跃 Pass: %u  |  裁剪 Pass: %u  |  Barrier: %u", R.ActivePasses, R.CulledPasses, R.BarrierCount);
                ImGui::Text("显存别名节省: %.2f MB", static_cast<double>(R.AliasedSavedBytes) / (1024.0 * 1024.0));
            }
            ImGui::TextColored(ImVec4(0.13f, 0.83f, 0.93f, 1.0f), "[Ctrl+悬停] 已锁定详情 · 同帧 %s 链路高亮中", FTag);
            ImGui::EndTooltip();
        }
    }

    // 5. Compact per-stage duration breakdown strip for the latest RHI-completed frame (N)
    if (!Frames.empty())
    {
        const FFrameTimelineSnapshot& LastF = Frames[LastCompleteIdx];
        ImGui::Separator();
        for (int L = 0; L < 4; ++L)
        {
            const auto Lane = static_cast<EThreadLane>(L);
            ImGui::TextDisabled("%-12s:", FThreadTimelineProfiler::GetLaneName(Lane));
            bool bAny = false;
            for (const auto& S : LastF.Spans)
            {
                if (S.Lane != Lane || S.Depth != 1) continue;
                ImGui::SameLine(0.0f, 8.0f);
                const ImVec2 P = ImGui::GetCursorScreenPos();
                DL->AddRectFilled(ImVec2(P.x, P.y + 4.0f), ImVec2(P.x + 8.0f, P.y + 12.0f), GetCategoryColor(S.Category), 2.0f);
                ImGui::Dummy(ImVec2(10.0f, 14.0f));
                ImGui::SameLine(0.0f, 2.0f);
                ImGui::Text("%s %.2fms", S.Name, S.GetDurationMs());
                bAny = true;
            }
            if (!bAny)
            {
                ImGui::SameLine(0.0f, 8.0f);
                ImGui::TextDisabled("(无采样)");
            }
        }
    }
}

void SProfilerPanel::Draw(
    const TArray<FStageRuntimeStats>& Stats,
    const FSceneGeometryStats& SceneStats,
    uint32 ActivePasses,
    uint32 CulledPasses,
    uint64 PeakTransientBytes,
    uint64 ValidationErrors,
    bool bFocusTimelineTab)
{
    const FString Title = LOCTEXT("Panel_Profiler", "内存与 GPU 剖析器").ToString() + "###ProfilerPanel";
    if (!ImGui::Begin(Title.c_str()))
    {
        ImGui::End();
        return;
    }

    if (ImGui::BeginTabBar("##ProfilerTabs"))
    {
        const ImGuiTabItemFlags TimelineFlags = bFocusTimelineTab ? ImGuiTabItemFlags_SetSelected : ImGuiTabItemFlags_None;
        if (ImGui::BeginTabItem("三线程流水线", nullptr, TimelineFlags))
        {
            DrawThreeThreadTimelineTab(SceneStats);
            ImGui::EndTabItem();
        }

        if (ImGui::BeginTabItem("GPU Pass 与显存"))
        {
            ImGui::Text("%s: %u   |   %s: %u   |   %s: %.2f MB   |   %s: ",
                LOCTEXT("Profiler_ActivePasses", "活跃 RDG Pass").ToString().c_str(), ActivePasses,
                LOCTEXT("Profiler_CulledPasses", "裁剪 Pass").ToString().c_str(), CulledPasses,
                LOCTEXT("Profiler_PeakTransient", "瞬态显存峰值").ToString().c_str(),
                static_cast<double>(PeakTransientBytes) / (1024.0 * 1024.0),
                LOCTEXT("Profiler_Validation", "Vulkan 验证错误").ToString().c_str());
            ImGui::SameLine();
            ImGui::TextColored(ValidationErrors == 0 ? ImVec4(0.35f, 0.92f, 0.55f, 1.0f) : ImVec4(1.0f, 0.35f, 0.35f, 1.0f),
                "%llu", static_cast<unsigned long long>(ValidationErrors));

            const float RealGpuFrameMs = GDynamicRHI ? GDynamicRHI->GetLastFrameGpuTotalMs() : 0.0f;
            float SumPassMs = 0.0f;
            for (const auto& S : Stats) { if (!S.bIsNull) SumPassMs += S.GpuTimeMs; }
            ImGui::TextDisabled("真实 GPU 帧总跨度 (FrameBegin~End): %.2f ms   |   各阶段跨度累计 (含并行重叠): %.2f ms",
                RealGpuFrameMs, SumPassMs);
            ImGui::Separator();
            if (ImGui::BeginTable("##ProfilerTable", 4, ImGuiTableFlags_Borders | ImGuiTableFlags_RowBg | ImGuiTableFlags_Resizable))
            {
                ImGui::TableSetupColumn(LOCTEXT("Profiler_Stage", "阶段").ToString().c_str());
                ImGui::TableSetupColumn(LOCTEXT("Profiler_Impl", "当前实现").ToString().c_str());
                ImGui::TableSetupColumn(LOCTEXT("Profiler_Time", "单阶段跨度 (ms)").ToString().c_str());
                ImGui::TableSetupColumn(LOCTEXT("Profiler_VRAM", "持久化显存").ToString().c_str());
                ImGui::TableHeadersRow();

                for (const auto& S : Stats)
                {
                    const bool bExpandable = !S.SubPassTimings.empty() &&
                                             (S.SubPassTimings.size() > 1 || S.StageId == "Shadow");
                    ImGui::TableNextRow();
                    ImGui::TableSetColumnIndex(0);
                    bool bOpen = false;
                    if (bExpandable)
                    {
                        ImGuiTreeNodeFlags Flags = ImGuiTreeNodeFlags_SpanFullWidth;
                        if (S.StageId == "Shadow") Flags |= ImGuiTreeNodeFlags_DefaultOpen;
                        bOpen = ImGui::TreeNodeEx(S.StageId.c_str(), Flags);
                    }
                    else
                    {
                        ImGui::TextUnformatted(S.StageId.c_str());
                    }
                    ImGui::TableSetColumnIndex(1);
                    if (S.bIsNull)
                        ImGui::TextDisabled("%s", S.ImplTypeName.c_str());
                    else
                        ImGui::TextUnformatted(S.ImplTypeName.c_str());
                    ImGui::TableSetColumnIndex(2);
                    ImGui::Text("%.3f", S.GpuTimeMs);
                    ImGui::TableSetColumnIndex(3);
                    ImGui::Text("%.2f MB", static_cast<double>(S.Footprint.GpuPersistentBytes) / (1024.0 * 1024.0));

                    if (bOpen)
                    {
                        for (const auto& Sub : S.SubPassTimings)
                        {
                            const float Pct = (S.GpuTimeMs > 1e-4f) ? (Sub.GpuTimeMs / S.GpuTimeMs * 100.0f) : 0.0f;
                            ImGui::TableNextRow();
                            ImGui::TableSetColumnIndex(0);
                            ImGui::TextDisabled("  %s", Sub.PassName.c_str());
                            ImGui::TableSetColumnIndex(1);
                            ImGui::TextDisabled("子 Pass");
                            ImGui::TableSetColumnIndex(2);
                            ImGui::Text("%.3f (%.1f%%)", Sub.GpuTimeMs, Pct);
                            ImGui::TableSetColumnIndex(3);
                            ImGui::TextDisabled("-");
                        }
                        ImGui::TreePop();
                    }
                }
                ImGui::EndTable();
            }
            ImGui::EndTabItem();
        }
        ImGui::EndTabBar();
    }
    ImGui::End();
}

namespace
{
    FString GetLocalizedStageLabel(ESceneImportStage Stage)
    {
        switch (Stage)
        {
        case ESceneImportStage::ParsingScene:       return LOCTEXT("Import_Stage_Parsing", "1. 解析场景描述 (.uscene)").ToString();
        case ESceneImportStage::HashingAndCache:    return LOCTEXT("Import_Stage_HashCache", "2. 全量哈希与缓存校验").ToString();
        case ESceneImportStage::ParsingGeometry:    return LOCTEXT("Import_Stage_ParseGeo", "3. 多线程解析几何与材质").ToString();
        case ESceneImportStage::BuildingGeometry:   return LOCTEXT("Import_Stage_BuildGeo", "4. 材质归并 / 去重 / 切线").ToString();
        case ESceneImportStage::OptimizingMeshlets: return LOCTEXT("Import_Stage_Meshlets", "5. LOD0 优化与 Meshlet").ToString();
        case ESceneImportStage::GeneratingLODs:     return LOCTEXT("Import_Stage_LODs", "6. 并行简化 LOD1").ToString();
        case ESceneImportStage::SavingCache:        return LOCTEXT("Import_Stage_SaveCache", "7. 写入 .uasset 缓存").ToString();
        case ESceneImportStage::DecodingTextures:   return LOCTEXT("Import_Stage_Textures", "8. 并行解码材质贴图").ToString();
        case ESceneImportStage::UploadingToGPU:     return LOCTEXT("Import_Stage_GPU", "9. 分帧上传至 GPU").ToString();
        case ESceneImportStage::Finalizing:         return LOCTEXT("Import_Stage_Finalizing", "10. 切换场景并重置管线").ToString();
        default:                                    return "...";
        }
    }
}

void SSceneImportModal::Draw(FSceneImportProgress* Progress, float ElapsedSeconds)
{
    if (!Progress)
    {
        SmoothedOverall = 0.0f;
        SmoothedStages.clear();
        return;
    }

    const FString Title = LOCTEXT("Import_Title", "正在导入场景 / 模型").ToString() + "###SceneImportProgressModal";
    ImGui::OpenPopup(Title.c_str());

    const ImGuiViewport* MainVP = ImGui::GetMainViewport();
    ImGui::SetNextWindowPos(
        ImVec2(MainVP->WorkPos.x + MainVP->WorkSize.x * 0.5f, MainVP->WorkPos.y + MainVP->WorkSize.y * 0.5f),
        ImGuiCond_Always,
        ImVec2(0.5f, 0.5f));
    ImGui::SetNextWindowSize(ImVec2(640.0f, 0.0f), ImGuiCond_Always);
    ImGui::SetNextWindowFocus();

    ImGuiWindowFlags Flags =
        ImGuiWindowFlags_NoResize |
        ImGuiWindowFlags_NoMove |
        ImGuiWindowFlags_NoCollapse |
        ImGuiWindowFlags_NoSavedSettings;

    if (ImGui::BeginPopupModal(Title.c_str(), nullptr, Flags))
    {
        FString TargetName, SourceInfo, ErrorText;
        TArray<FImportStageSnapshot> Stages;
        float OverallTarget = 0.0f;
        ESceneImportStage ActiveStage = ESceneImportStage::ParsingScene;
        uint32 WorkerCount = 1;
        Progress->GetSnapshot(TargetName, SourceInfo, ErrorText, Stages, OverallTarget, ActiveStage, WorkerCount);

        if (SmoothedStages.size() != Stages.size())
        {
            SmoothedStages.assign(Stages.size(), 0.0f);
        }

        const bool bCancelling = Progress->IsCancelled();
        if (OverallTarget < SmoothedOverall)
        {
            SmoothedOverall = OverallTarget;
        }
        else
        {
            SmoothedOverall += (OverallTarget - SmoothedOverall) * 0.30f;
            if (std::abs(OverallTarget - SmoothedOverall) < 0.002f) SmoothedOverall = OverallTarget;
        }

        // Header: Target name + source size + parallel worker count
        ImGui::TextUnformatted(TargetName.c_str());
        if (!SourceInfo.empty())
        {
            ImGui::SameLine();
            ImGui::TextDisabled("  %s", SourceInfo.c_str());
        }
        const FString WorkersText = std::to_string(WorkerCount) + " " + LOCTEXT("Import_Workers", "线程并行").ToString();
        const float MetaWidth = ImGui::CalcTextSize(WorkersText.c_str()).x;
        const float HeaderAvail = ImGui::GetContentRegionAvail().x;
        if (HeaderAvail > MetaWidth + 16.0f)
        {
            ImGui::SameLine();
            ImGui::SetCursorPosX(ImGui::GetCursorPosX() + HeaderAvail - MetaWidth);
            ImGui::TextColored(ImVec4(0.55f, 0.82f, 1.0f, 1.0f), "%s", WorkersText.c_str());
        }

        // Overall progress bar
        const bool bAllDone = (OverallTarget >= 0.999f) && !bCancelling && ErrorText.empty();
        const ImVec4 OverallCol = bCancelling
            ? ImVec4(0.85f, 0.50f, 0.16f, 1.0f)
            : (bAllDone ? ImVec4(0.18f, 0.72f, 0.38f, 1.0f) : ImVec4(0.20f, 0.64f, 0.96f, 1.0f));
        char OverallOverlay[96]{};
        if (bCancelling)
        {
            const FString CancelStr = LOCTEXT("Import_Cancelling", "正在安全取消后台任务...").ToString();
            std::snprintf(OverallOverlay, sizeof(OverallOverlay), "%s", CancelStr.c_str());
        }
        else if (bAllDone)
        {
            std::snprintf(OverallOverlay, sizeof(OverallOverlay), "%s 100%%", LOCTEXT("Import_AllDone", "全部完成").ToString().c_str());
        }
        else
        {
            std::snprintf(OverallOverlay, sizeof(OverallOverlay), "%s %.0f%%", LOCTEXT("Import_TotalProgress", "总进度").ToString().c_str(), SmoothedOverall * 100.0f);
        }
        ImGui::PushStyleColor(ImGuiCol_PlotHistogram, OverallCol);
        ImGui::ProgressBar(bAllDone ? 1.0f : SmoothedOverall, ImVec2(-1.0f, 24.0f), OverallOverlay);
        ImGui::PopStyleColor();

        ImGui::Spacing();
        ImGui::Separator();
        ImGui::Spacing();

        // Detailed per-stage progress bar list (completed & skipped items remain visible as 100% bars)
        FString ActiveDetail;
        if (ImGui::BeginTable("ImportStagesTable", 2, ImGuiTableFlags_SizingStretchProp | ImGuiTableFlags_RowBg | ImGuiTableFlags_BordersInnerH))
        {
            ImGui::TableSetupColumn("Stage", ImGuiTableColumnFlags_WidthFixed, 210.0f);
            ImGui::TableSetupColumn("Progress", ImGuiTableColumnFlags_WidthStretch, 1.0f);

            const FString PendingText = LOCTEXT("Import_Status_Pending", "等待中").ToString();
            const FString CachedText = LOCTEXT("Import_Status_Cached", "已跳过 / 缓存").ToString();
            const FString FailedText = LOCTEXT("Import_Status_Failed", "失败").ToString();
            const FString CancelStatusText = LOCTEXT("Import_Status_Cancelled", "已取消").ToString();

            for (size_t i = 0; i < Stages.size(); ++i)
            {
                const auto& S = Stages[i];
                if (S.Status == EImportStageStatus::Running && !S.Detail.empty())
                {
                    ActiveDetail = S.Detail;
                }

                // Smooth only active stage bar; completed/skipped snap directly to 100%
                float DisplayP = S.Progress01;
                if (S.Status == EImportStageStatus::Running)
                {
                    if (DisplayP < SmoothedStages[i]) SmoothedStages[i] = DisplayP;
                    else
                    {
                        SmoothedStages[i] += (DisplayP - SmoothedStages[i]) * 0.35f;
                        if (std::abs(DisplayP - SmoothedStages[i]) < 0.002f) SmoothedStages[i] = DisplayP;
                    }
                    DisplayP = SmoothedStages[i];
                }
                else if (S.Status == EImportStageStatus::Completed || S.Status == EImportStageStatus::SkippedCached)
                {
                    SmoothedStages[i] = 1.0f;
                    DisplayP = 1.0f;
                }
                else
                {
                    SmoothedStages[i] = S.Progress01;
                }

                ImGui::TableNextRow();
                ImGui::TableSetColumnIndex(0);

                const FString StageLabel = GetLocalizedStageLabel(S.Stage);
                switch (S.Status)
                {
                case EImportStageStatus::Completed:
                    ImGui::TextColored(ImVec4(0.32f, 0.86f, 0.48f, 1.0f), "[✓]");
                    ImGui::SameLine(0.0f, 5.0f);
                    ImGui::TextUnformatted(StageLabel.c_str());
                    break;
                case EImportStageStatus::SkippedCached:
                    ImGui::TextColored(ImVec4(0.32f, 0.78f, 0.82f, 1.0f), "[✓]");
                    ImGui::SameLine(0.0f, 5.0f);
                    ImGui::TextDisabled("%s", StageLabel.c_str());
                    break;
                case EImportStageStatus::Running:
                    ImGui::TextColored(ImVec4(0.42f, 0.82f, 1.0f, 1.0f), "[»]");
                    ImGui::SameLine(0.0f, 5.0f);
                    ImGui::TextColored(ImVec4(0.92f, 0.96f, 1.0f, 1.0f), "%s", StageLabel.c_str());
                    break;
                case EImportStageStatus::Failed:
                    ImGui::TextColored(ImVec4(0.95f, 0.32f, 0.32f, 1.0f), "[✕]");
                    ImGui::SameLine(0.0f, 5.0f);
                    ImGui::TextColored(ImVec4(0.95f, 0.45f, 0.45f, 1.0f), "%s", StageLabel.c_str());
                    break;
                case EImportStageStatus::Cancelled:
                    ImGui::TextColored(ImVec4(0.95f, 0.62f, 0.25f, 1.0f), "[✕]");
                    ImGui::SameLine(0.0f, 5.0f);
                    ImGui::TextDisabled("%s", StageLabel.c_str());
                    break;
                default:
                    ImGui::TextDisabled("[·]");
                    ImGui::SameLine(0.0f, 5.0f);
                    ImGui::TextDisabled("%s", StageLabel.c_str());
                    break;
                }

                ImGui::TableSetColumnIndex(1);

                ImVec4 BarCol(0.24f, 0.26f, 0.30f, 1.0f);
                char StageOverlay[192]{};

                switch (S.Status)
                {
                case EImportStageStatus::Completed:
                    BarCol = ImVec4(0.16f, 0.62f, 0.34f, 1.0f);
                    if (!S.Detail.empty())
                    {
                        std::snprintf(StageOverlay, sizeof(StageOverlay), "100%% · %.2fs · %s", S.ElapsedSeconds, S.Detail.c_str());
                    }
                    else
                    {
                        std::snprintf(StageOverlay, sizeof(StageOverlay), "100%% · %.2fs", S.ElapsedSeconds);
                    }
                    break;
                case EImportStageStatus::SkippedCached:
                    BarCol = ImVec4(0.14f, 0.48f, 0.52f, 1.0f);
                    if (!S.Detail.empty())
                    {
                        std::snprintf(StageOverlay, sizeof(StageOverlay), "%s · 100%%", S.Detail.c_str());
                    }
                    else
                    {
                        std::snprintf(StageOverlay, sizeof(StageOverlay), "%s · 100%%", CachedText.c_str());
                    }
                    break;
                case EImportStageStatus::Running:
                    BarCol = ImVec4(0.18f, 0.58f, 0.92f, 1.0f);
                    if (S.TotalUnits > 0)
                    {
                        if (!S.UnitLabel.empty())
                        {
                            std::snprintf(StageOverlay, sizeof(StageOverlay), "%.0f%% (%llu/%llu %s) · %.1fs",
                                DisplayP * 100.0f,
                                static_cast<unsigned long long>(S.CompletedUnits),
                                static_cast<unsigned long long>(S.TotalUnits),
                                S.UnitLabel.c_str(),
                                S.ElapsedSeconds);
                        }
                        else
                        {
                            std::snprintf(StageOverlay, sizeof(StageOverlay), "%.0f%% (%llu/%llu) · %.1fs",
                                DisplayP * 100.0f,
                                static_cast<unsigned long long>(S.CompletedUnits),
                                static_cast<unsigned long long>(S.TotalUnits),
                                S.ElapsedSeconds);
                        }
                    }
                    else
                    {
                        std::snprintf(StageOverlay, sizeof(StageOverlay), "%.0f%% · %.1fs", DisplayP * 100.0f, S.ElapsedSeconds);
                    }
                    break;
                case EImportStageStatus::Failed:
                    BarCol = ImVec4(0.78f, 0.22f, 0.22f, 1.0f);
                    std::snprintf(StageOverlay, sizeof(StageOverlay), "%s", FailedText.c_str());
                    break;
                case EImportStageStatus::Cancelled:
                    BarCol = ImVec4(0.76f, 0.45f, 0.14f, 1.0f);
                    std::snprintf(StageOverlay, sizeof(StageOverlay), "%s", CancelStatusText.c_str());
                    break;
                default:
                    BarCol = ImVec4(0.24f, 0.26f, 0.30f, 1.0f);
                    std::snprintf(StageOverlay, sizeof(StageOverlay), "%s", PendingText.c_str());
                    break;
                }

                ImGui::PushStyleColor(ImGuiCol_PlotHistogram, BarCol);
                ImGui::ProgressBar(DisplayP, ImVec2(-1.0f, 18.0f), StageOverlay);
                ImGui::PopStyleColor();

                if (ImGui::IsItemHovered() && (!S.Detail.empty() || S.ElapsedSeconds > 0.0f))
                {
                    ImGui::BeginTooltip();
                    ImGui::TextUnformatted(StageLabel.c_str());
                    if (!S.Detail.empty()) ImGui::TextDisabled("%s", S.Detail.c_str());
                    if (S.ElapsedSeconds > 0.0f) ImGui::Text("耗时: %.3fs", S.ElapsedSeconds);
                    ImGui::EndTooltip();
                }
            }
            ImGui::EndTable();
        }

        ImGui::Spacing();
        if (!ErrorText.empty())
        {
            ImGui::TextColored(ImVec4(0.95f, 0.35f, 0.35f, 1.0f), "%s", ErrorText.c_str());
        }
        else if (!ActiveDetail.empty())
        {
            const FString DetailPrefix = LOCTEXT("Import_CurrentDetail", "当前处理").ToString();
            ImGui::TextDisabled("%s: %s", DetailPrefix.c_str(), ActiveDetail.c_str());
        }
        else
        {
            ImGui::TextDisabled(" ");
        }

        ImGui::Separator();
        const FString ElapsedLabel = LOCTEXT("Import_Elapsed", "总耗时").ToString();
        ImGui::Text("%s: %.1fs", ElapsedLabel.c_str(), ElapsedSeconds);

        const bool bCanCancel = !bCancelling &&
            !bAllDone &&
            ActiveStage != ESceneImportStage::UploadingToGPU &&
            ActiveStage != ESceneImportStage::Finalizing;

        ImGui::SameLine();
        const float BtnWidth = 110.0f;
        const float Avail = ImGui::GetContentRegionAvail().x;
        if (Avail > BtnWidth)
        {
            ImGui::SetCursorPosX(ImGui::GetCursorPosX() + Avail - BtnWidth);
        }
        const FString CancelBtnText = LOCTEXT("Import_CancelBtn", "取消导入").ToString();
        ImGui::BeginDisabled(!bCanCancel);
        if (ImGui::Button(CancelBtnText.c_str(), ImVec2(BtnWidth, 0.0f)))
        {
            Progress->RequestCancel();
        }
        ImGui::EndDisabled();

        ImGui::EndPopup();
    }
}
