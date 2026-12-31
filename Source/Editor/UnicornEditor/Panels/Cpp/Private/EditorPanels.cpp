#include "EditorPanelsInternal.h"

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

        const ImVec2 PanelPos = ImGui::GetCursorScreenPos();
        ImDrawList* BgDL = ImGui::GetWindowDrawList();
        if (Avail.x > 1.0f && Avail.y > 1.0f)
        {
            BgDL->AddRectFilled(PanelPos, ImVec2(PanelPos.x + Avail.x, PanelPos.y + Avail.y), EditorUI::UiHexCol32(0x0B0E14));
        }

        // Preserve render target aspect ratio inside the viewport panel (letterbox/pillarbox when fixed preset differs)
        ImVec2 DrawPos = PanelPos;
        ImVec2 DrawSize = Avail;
        if (Avail.x > 1.0f && Avail.y > 1.0f && CurrentRTSize.X > 0 && CurrentRTSize.Y > 0)
        {
            const float AvailAspect = Avail.x / Avail.y;
            const float RTAspect = static_cast<float>(CurrentRTSize.X) / static_cast<float>(CurrentRTSize.Y);
            if (std::abs(RTAspect - AvailAspect) > 0.01f)
            {
                if (RTAspect > AvailAspect)
                {
                    DrawSize.x = Avail.x;
                    DrawSize.y = Avail.x / RTAspect;
                    DrawPos.y = PanelPos.y + (Avail.y - DrawSize.y) * 0.5f;
                }
                else
                {
                    DrawSize.y = Avail.y;
                    DrawSize.x = Avail.y * RTAspect;
                    DrawPos.x = PanelPos.x + (Avail.x - DrawSize.x) * 0.5f;
                }
            }
        }

        if (ImGuiViewportTexId && DrawSize.x > 1.0f && DrawSize.y > 1.0f)
        {
            ImGui::SetCursorScreenPos(DrawPos);
            ImGui::Image(reinterpret_cast<ImTextureID>(ImGuiViewportTexId), DrawSize);
        }
        // Keep full Avail reserved so child layouts and hover checks cover letterbox bars too
        ImGui::SetCursorScreenPos(PanelPos);
        ImGui::Dummy(ImVec2(std::max(1.0f, Avail.x), std::max(1.0f, Avail.y)));
        Res.bHovered = ImGui::IsWindowHovered();

        const ImVec2 ImgPos = DrawPos;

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
                    DrawPos.x, DrawPos.y, DrawSize.x, DrawSize.y,
                    Res.bHovered, bAllowGizmo);
            }
        }

        // Obsidian pill overlay badge (FPS, resolution, active pipeline) matching Reference 1
        ImDrawList* DL = ImGui::GetWindowDrawList();
        const float HudScale = EditorUI::GetEditorUiScale();
        char Overlay[256]{};
        if (Pipeline.GetGraphAsset().GetPipelineMode() == ERenderPipelineMode::RayTracing)
        {
            const uint32 ActiveSPP = (Pipeline.GetGraphAsset().GetStageImpl("RayTracingCore") == "ReSTIRPTPass")
                ? Pipeline.ReSTIRPTPass.SamplesPerPixel
                : Pipeline.UnbiasedPathTracerPass.SamplesPerPixel;
            std::snprintf(Overlay, sizeof(Overlay), "FPS: %.1f | %dx%d | 纯光追: %s + %s + %s (Accum=%u, SPP=%u)",
                Fps, CurrentRTSize.X, CurrentRTSize.Y,
                Pipeline.GetGraphAsset().GetStageImpl("RayTracingCore").c_str(),
                Pipeline.GetGraphAsset().GetStageImpl("RayTracingAccumulation").c_str(),
                Pipeline.GetGraphAsset().GetStageImpl("RayTracingDenoiser").c_str(),
                Pipeline.ProgressiveAccumPass.GetAccumulatedFrames(),
                ActiveSPP);
        }
        else
        {
            std::snprintf(Overlay, sizeof(Overlay), "FPS: %.1f | %dx%d | %s + %s",
                Fps, CurrentRTSize.X, CurrentRTSize.Y,
                Pipeline.GetGraphAsset().GetStageImpl("Visibility").c_str(),
                Pipeline.GetGraphAsset().GetStageImpl("DeferredLighting").c_str());
        }
        const ImVec2 TextSize = ImGui::CalcTextSize(Overlay);
        const ImVec2 PillMin(ImgPos.x + 10.0f, ImgPos.y + 10.0f);
        const ImVec2 PillMax(PillMin.x + 28.0f * HudScale + TextSize.x, PillMin.y + 8.0f * HudScale + TextSize.y);
        DL->AddRectFilled(PillMin, PillMax, EditorUI::UiHexCol32(0x0F1219, 218), 6.0f * HudScale);
        DL->AddRect(PillMin, PillMax, EditorUI::UiHexCol32(0x2A3244, 220), 6.0f * HudScale, 0, 1.0f);
        DL->AddCircleFilled(ImVec2(PillMin.x + 11.0f * HudScale, (PillMin.y + PillMax.y) * 0.5f), 3.5f * HudScale,
            Pipeline.GetGraphAsset().GetPipelineMode() == ERenderPipelineMode::RayTracing ? EditorUI::UiHexCol32(0xF59E0B) : EditorUI::UiHexCol32(0x38BDF8));
        DL->AddText(ImVec2(PillMin.x + 20.0f * HudScale, PillMin.y + 4.0f * HudScale), EditorUI::UiHexCol32(0xE8EDF5), Overlay);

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
            const ImVec2 GMin(ImgPos.x + 10.0f, PillMax.y + 5.0f);
            const ImVec2 GMax(GMin.x + 18.0f * HudScale + GeoSz.x, GMin.y + 7.0f * HudScale + GeoSz.y);
            DL->AddRectFilled(GMin, GMax, EditorUI::UiHexCol32(0x0F1219, 200), 6.0f * HudScale);
            DL->AddRect(GMin, GMax, EditorUI::UiHexCol32(0x262D3D, 200), 6.0f * HudScale, 0, 1.0f);
            DL->AddText(ImVec2(GMin.x + 9.0f * HudScale, GMin.y + 3.5f * HudScale), EditorUI::UiHexCol32(0x93C5FD), GeoOverlay);
        }

        // Bottom-left camera coordinate pill matching Reference 1
        if (World && Avail.y > 140.0f)
        {
            char CamBuf[128]{};
            std::snprintf(CamBuf, sizeof(CamBuf), "相机: (%.1f, %.1f, %.1f) cm  |  速度: %.0f cm/s",
                World->Camera.Position.X, World->Camera.Position.Y, World->Camera.Position.Z, World->Camera.MoveSpeed);
            const ImVec2 CSz = ImGui::CalcTextSize(CamBuf);
            const ImVec2 CMin(ImgPos.x + 10.0f, ImgPos.y + Avail.y - CSz.y - 16.0f * HudScale);
            const ImVec2 CMax(CMin.x + 18.0f * HudScale + CSz.x, CMin.y + 7.0f * HudScale + CSz.y);
            DL->AddRectFilled(CMin, CMax, EditorUI::UiHexCol32(0x0F1219, 210), 6.0f * HudScale);
            DL->AddRect(CMin, CMax, EditorUI::UiHexCol32(0x2A3244, 210), 6.0f * HudScale, 0, 1.0f);
            DL->AddText(ImVec2(CMin.x + 9.0f * HudScale, CMin.y + 3.5f * HudScale), EditorUI::UiHexCol32(0xCBD5E1), CamBuf);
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

            ImGui::SetCursorScreenPos(ImVec2(ImgPos.x + Avail.x - TotalBarW - 10.0f, ImgPos.y + 10.0f));
            if (bShowGizmoBtns)
            {
                auto DrawModeBtn = [&](const char* Label, EGizmoMode Mode)
                {
                    const bool bActive = (GizmoMode == Mode);
                    ImGui::PushStyleColor(ImGuiCol_Button, bActive ? EditorUI::UiHexRGBA(0x2563EB, 0.95f) : EditorUI::UiHexRGBA(0x0F1219, 0.85f));
                    ImGui::PushStyleColor(ImGuiCol_Border, bActive ? EditorUI::UiHexRGBA(0x60A5FA, 0.9f) : EditorUI::UiHexRGBA(0x2A3244, 0.9f));
                    ImGui::PushStyleColor(ImGuiCol_Text, bActive ? ImVec4(1, 1, 1, 1) : EditorUI::UiHexRGBA(0xCBD5E1));
                    if (ImGui::SmallButton(Label)) GizmoMode = Mode;
                    ImGui::PopStyleColor(3);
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
                ImGui::PushStyleVar(ImGuiStyleVar_FrameRounding, 4.0f);
                ImGui::PushStyleColor(ImGuiCol_FrameBg, EditorUI::UiHexRGBA(0x0F1219, 0.86f));
                ImGui::PushStyleColor(ImGuiCol_FrameBgHovered, EditorUI::UiHexRGBA(0x181E2B, 0.94f));
                ImGui::PushStyleColor(ImGuiCol_FrameBgActive, EditorUI::UiHexRGBA(0x2563EB, 0.95f));
                ImGui::PushStyleColor(ImGuiCol_Border, EditorUI::UiHexRGBA(0x2A3244, 0.9f));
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
                ImGui::PopStyleColor(4);
                ImGui::PopStyleVar(2);
                if (ImGui::IsItemHovered())
                {
                    ImGui::SetTooltip("%s", SpeedTip.c_str());
                }
            }
        }

        if (InOutInspect.IsActive())
        {
            ImGui::SetCursorScreenPos(ImVec2(ImgPos.x + 10.0f, PillMax.y + (bShowSceneStatsHud ? 32.0f : 6.0f)));
            ImGui::PushStyleColor(ImGuiCol_Button, EditorUI::UiHexRGBA(0x0891B2, 0.92f));
            ImGui::PushStyleColor(ImGuiCol_Border, EditorUI::UiHexRGBA(0x38BDF8, 0.95f));
            ImGui::PushStyleColor(ImGuiCol_Text, ImVec4(1, 1, 1, 1));
            const FString Label = InOutInspect.DisplayLabel.empty() ? InOutInspect.PinName : InOutInspect.DisplayLabel;
            const FString BtnText = "● 输出预览: " + Label + "  [" +
                LOCTEXT("Toolbar_ClearInspect", "恢复最终画面").ToString() + "]";
            if (ImGui::Button(BtnText.c_str()))
            {
                InOutInspect.Clear();
            }
            ImGui::PopStyleColor(3);
        }
    }
    ImGui::End();
    ImGui::PopStyleVar();
    return Res;
}

