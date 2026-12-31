#include "RenderGraphEditorPanel.h"
#include "DynamicRHI.h"
#include "Misc/Paths.h"
#include "Localization/LocalizationManager.h"

#include <imgui.h>
#include <cstdio>

namespace
{
    FString FormatBytes(uint64 Bytes)
    {
        char Buf[64]{};
        if (Bytes >= 1024ull * 1024ull)
        {
            std::snprintf(Buf, sizeof(Buf), "%.2f MB", static_cast<double>(Bytes) / (1024.0 * 1024.0));
        }
        else if (Bytes >= 1024ull)
        {
            std::snprintf(Buf, sizeof(Buf), "%.1f KB", static_cast<double>(Bytes) / 1024.0);
        }
        else
        {
            std::snprintf(Buf, sizeof(Buf), "%llu B", static_cast<unsigned long long>(Bytes));
        }
        return Buf;
    }

    const char* FormatToShortName(EPixelFormat Fmt)
    {
        switch (Fmt)
        {
        case EPixelFormat::R8G8B8A8_UNORM:     return "RGBA8";
        case EPixelFormat::R8G8B8A8_SRGB:      return "RGBA8_sRGB";
        case EPixelFormat::B8G8R8A8_SRGB:      return "BGRA8_sRGB";
        case EPixelFormat::R16G16_SFLOAT:      return "RG16F";
        case EPixelFormat::R16G16B16A16_UNORM: return "RGBA16";
        case EPixelFormat::R16G16B16A16_SFLOAT:return "RGBA16F";
        case EPixelFormat::R32_SFLOAT:         return "R32F";
        case EPixelFormat::D32_SFLOAT:         return "D32F";
        default:                               return "Buffer";
        }
    }

    ImU32 StageHeaderColor(const FString& StageId, bool bIsNull)
    {
        if (bIsNull) return IM_COL32(68, 72, 80, 160);
        if (StageId == "SkeletalSkinning")    return IM_COL32(198, 92, 82, 255);
        if (StageId == "Visibility")          return IM_COL32(42, 108, 168, 255);
        if (StageId == "DeferredDecal")       return IM_COL32(158, 66, 134, 255);
        if (StageId == "Shadow")              return IM_COL32(138, 104, 42, 255);
        if (StageId == "DeferredLighting")    return IM_COL32(168, 92, 48, 255);
        if (StageId == "GlobalIllumination")  return IM_COL32(44, 146, 128, 255);
        if (StageId == "GIDenoiser")          return IM_COL32(64, 152, 168, 255);
        if (StageId == "LightingComposite")   return IM_COL32(72, 134, 88, 255);
        if (StageId == "SkyAndCloud")         return IM_COL32(58, 128, 198, 255);
        if (StageId == "Translucency")        return IM_COL32(52, 168, 178, 255);
        if (StageId == "ParticleAndBillboard")return IM_COL32(192, 118, 52, 255);
        if (StageId == "TemporalAA")          return IM_COL32(84, 154, 198, 255);
        if (StageId == "RayTracingCore")      return IM_COL32(204, 118, 42, 255);
        if (StageId == "RayTracingAccumulation") return IM_COL32(42, 152, 168, 255);
        if (StageId == "RayTracingDenoiser")  return IM_COL32(64, 152, 168, 255);
        if (StageId == "PostProcess")         return IM_COL32(118, 74, 158, 255);
        return IM_COL32(62, 122, 108, 255);
    }

    EPinInspectMode PinNameToInspectMode(const FString& PinName)
    {
        if (PinName == "GBufferA")      return EPinInspectMode::Albedo;
        if (PinName == "GBufferB")      return EPinInspectMode::WorldNormal;
        if (PinName == "SceneDepth")    return EPinInspectMode::SceneDepth;
        if (PinName == "MotionVector")  return EPinInspectMode::MotionVector;
        if (PinName == "HiZPyramid")    return EPinInspectMode::HiZPyramid;
        if (PinName == "ShadowAtlas")    return EPinInspectMode::ShadowAtlas;
        if (PinName == "SceneColorHDR")  return EPinInspectMode::HDRACES;
        if (PinName == "SSGIIrradiance") return EPinInspectMode::HDRACES;
        if (PinName == "DDGIIrradiance") return EPinInspectMode::HDRACES;
        if (PinName == "GIIrradiance")   return EPinInspectMode::HDRACES;
        if (PinName == "DDGIAtlas")      return EPinInspectMode::HDRACES;
        if (PinName == "CompositeHDR")   return EPinInspectMode::HDRACES;
        if (PinName == "SkyAndCloudHDR") return EPinInspectMode::HDRACES;
        if (PinName == "TranslucentHDR") return EPinInspectMode::HDRACES;
        if (PinName == "ParticleHDR")    return EPinInspectMode::HDRACES;
        if (PinName == "TemporalAAHDR")  return EPinInspectMode::HDRACES;
        if (PinName == "PathTracingHDR") return EPinInspectMode::HDRACES;
        if (PinName == "AccumulatedHDR") return EPinInspectMode::HDRACES;
        if (PinName == "DenoisedHDR")    return EPinInspectMode::HDRACES;
        if (PinName == "PTGuideAlbedo")  return EPinInspectMode::Albedo;
        if (PinName == "PTGuideNormalDepth") return EPinInspectMode::WorldNormal;
        if (PinName == "PTMotionVector") return EPinInspectMode::MotionVector;
        return EPinInspectMode::RawPassthrough;
    }

    bool IsInspectablePin(const FString& PinName)
    {
        return PinName == "GBufferA" || PinName == "GBufferB" ||
               PinName == "SceneDepth" || PinName == "HiZPyramid" ||
               PinName == "MotionVector" || PinName == "ShadowAtlas" || PinName == "SceneColorHDR" ||
               PinName == "SSGIIrradiance" || PinName == "DDGIIrradiance" ||
               PinName == "GIIrradiance" || PinName == "DDGIAtlas" ||
               PinName == "CompositeHDR" || PinName == "SkyAndCloudHDR" ||
               PinName == "TranslucentHDR" || PinName == "ParticleHDR" ||
               PinName == "TemporalAAHDR" || PinName == "PathTracingHDR" ||
               PinName == "AccumulatedHDR" || PinName == "DenoisedHDR" ||
               PinName == "PTGuideAlbedo" || PinName == "PTGuideNormalDepth" ||
               PinName == "PTMotionVector";
    }

    void DrawDashedRect(ImDrawList* DL, ImVec2 P0, ImVec2 P1, ImU32 Color, float Rounding, float Thickness, float DashLen = 7.0f)
    {
        auto DrawSeg = [&](ImVec2 A, ImVec2 B)
        {
            const float Dx = B.x - A.x;
            const float Dy = B.y - A.y;
            const float Len = std::sqrt(Dx * Dx + Dy * Dy);
            if (Len <= 1.0f) return;
            const float Step = DashLen * 1.8f;
            for (float T = 0.0f; T < Len; T += Step)
            {
                const float T0 = T / Len;
                const float T1 = std::min(T + DashLen, Len) / Len;
                DL->AddLine(ImVec2(A.x + Dx * T0, A.y + Dy * T0), ImVec2(A.x + Dx * T1, A.y + Dy * T1), Color, Thickness);
            }
        };
        (void)Rounding;
        DrawSeg(ImVec2(P0.x, P0.y), ImVec2(P1.x, P0.y));
        DrawSeg(ImVec2(P1.x, P0.y), ImVec2(P1.x, P1.y));
        DrawSeg(ImVec2(P1.x, P1.y), ImVec2(P0.x, P1.y));
        DrawSeg(ImVec2(P0.x, P1.y), ImVec2(P0.x, P0.y));
    }

    void DrawDashedBezier(ImDrawList* DL, ImVec2 P0, ImVec2 P1, ImVec2 P2, ImVec2 P3, ImU32 Color, float Thickness)
    {
        constexpr int Segments = 24;
        for (int i = 0; i < Segments; i += 2)
        {
            const float T0 = static_cast<float>(i) / Segments;
            const float T1 = static_cast<float>(i + 1) / Segments;
            auto Eval = [&](float T) -> ImVec2
            {
                const float U = 1.0f - T;
                const float B0 = U * U * U;
                const float B1 = 3.0f * U * U * T;
                const float B2 = 3.0f * U * T * T;
                const float B3 = T * T * T;
                return ImVec2(
                    B0 * P0.x + B1 * P1.x + B2 * P2.x + B3 * P3.x,
                    B0 * P0.y + B1 * P1.y + B2 * P2.y + B3 * P3.y);
            };
            DL->AddLine(Eval(T0), Eval(T1), Color, Thickness);
        }
    }

    void DrawCtrlHoverTooltip(
        const FRenderStageSlot& Slot,
        const FRenderPass* Pass,
        const FStageRuntimeStats* Stat,
        const FIntPoint& ViewportSize)
    {
        if (!Pass) return;
        const auto& D = Pass->GetDesc();
        const auto FP = Pass->GetMemoryFootprint(ViewportSize);
        const float GpuMs = Stat ? Stat->GpuTimeMs : 0.0f;

        const float DpiScale = std::max(1.0f, ImGui::GetFontSize() / 16.0f);
        ImGui::SetNextWindowSizeConstraints(
            ImVec2(430.0f * DpiScale, 0.0f),
            ImVec2(620.0f * DpiScale, 680.0f * DpiScale));
        ImGui::BeginTooltip();
        ImGui::PushStyleColor(ImGuiCol_Text, D.bIsNullImplementation ? ImVec4(0.75f, 0.78f, 0.82f, 1.0f) : ImVec4(0.38f, 0.88f, 1.0f, 1.0f));
        ImGui::Text("%s  [%s]", D.DisplayName.ToString().c_str(), Slot.DisplayName.ToString().c_str());
        ImGui::PopStyleColor();
        ImGui::SameLine();
        ImGui::TextDisabled("| %s: %.2f ms", LOCTEXT("RG_GpuTime", "GPU 耗时").ToString().c_str(), GpuMs);
        ImGui::Separator();

        ImGui::TextColored(ImVec4(0.95f, 0.86f, 0.45f, 1.0f), "%s", LOCTEXT("RG_Brief", "功能简介:").ToString().c_str());
        ImGui::TextWrapped("%s", D.BriefDescription.ToString().c_str());
        ImGui::Spacing();

        if (!D.Inputs.empty())
        {
            ImGui::TextColored(ImVec4(0.55f, 0.88f, 0.65f, 1.0f), "%s", LOCTEXT("RG_Inputs", "输入端口:").ToString().c_str());
            for (const auto& P : D.Inputs)
            {
                ImGui::BulletText("%s (%s)  [%s | %.1fx]",
                    P.DisplayName.ToString().c_str(), P.Name.c_str(), FormatToShortName(P.Format), P.ResolutionScale);
            }
            ImGui::Spacing();
        }

        if (!D.Outputs.empty())
        {
            ImGui::TextColored(ImVec4(0.45f, 0.82f, 1.0f, 1.0f), "%s", LOCTEXT("RG_Outputs", "输出端口:").ToString().c_str());
            for (const auto& P : D.Outputs)
            {
                ImGui::BulletText("%s (%s)  [%s | %.1fx]",
                    P.DisplayName.ToString().c_str(), P.Name.c_str(), FormatToShortName(P.Format), P.ResolutionScale);
            }
            ImGui::Spacing();
        }

        if (!D.PrivateResources.empty())
        {
            ImGui::TextColored(ImVec4(0.95f, 0.68f, 0.42f, 1.0f), "%s", LOCTEXT("RG_PrivateRes", "私有持久化资源:").ToString().c_str());
            for (const auto& R : D.PrivateResources)
            {
                ImGui::BulletText("%s  [%s]  RAM:%s | VRAM:%s",
                    R.DisplayName.ToString().c_str(), R.SpecSummary.c_str(),
                    FormatBytes(R.CpuMemoryBytes).c_str(), FormatBytes(R.GpuMemoryBytes).c_str());
            }
            ImGui::Spacing();
        }

        ImGui::Separator();
        ImGui::TextColored(ImVec4(0.90f, 0.92f, 0.96f, 1.0f), "%s (%dx%d)",
            LOCTEXT("RG_MemSummary", "资源占用汇总:").ToString().c_str(), ViewportSize.X, ViewportSize.Y);
        ImGui::BulletText("%s: %s", LOCTEXT("RG_CpuMem", "CPU 私有内存").ToString().c_str(), FormatBytes(FP.CpuPersistentBytes).c_str());
        ImGui::BulletText("%s: %s", LOCTEXT("RG_GpuPersistent", "GPU 私有持久化显存").ToString().c_str(), FormatBytes(FP.GpuPersistentBytes).c_str());
        ImGui::BulletText("%s: %s", LOCTEXT("RG_GpuTransient", "GPU 临时显存估算").ToString().c_str(), FormatBytes(FP.GpuTransientEstBytes).c_str());
        ImGui::EndTooltip();
    }
}

void SRenderGraphEditor::Draw(
    FRenderPipeline& Pipeline,
    const TArray<FStageRuntimeStats>& Stats,
    const FIntPoint& ViewportSize,
    FPinInspectSelection& InOutInspect)
{
    const FString PanelTitle = LOCTEXT("Panel_RenderGraph", "特效图编辑器").ToString() + "###RenderGraphPanel";
    if (!ImGui::Begin(PanelTitle.c_str()))
    {
        ImGui::End();
        return;
    }

    const FString DefaultGraphPath = FPaths::ContentDir() + "/Engine/RenderGraphs/Default.ugraph";
    if (ImGui::Button(LOCTEXT("RG_SavePreset", "保存 .ugraph").ToString().c_str()))
    {
        StatusToast = Pipeline.SaveGraphAsset(DefaultGraphPath) ? "已保存 Default.ugraph" : "保存失败";
        StatusToastTimer = 2.5f;
    }
    ImGui::SameLine();
    if (ImGui::Button(LOCTEXT("RG_ReloadPreset", "重新加载").ToString().c_str()))
    {
        StatusToast = Pipeline.LoadGraphAsset(DefaultGraphPath) ? "已重新加载 Default.ugraph" : "加载失败";
        StatusToastTimer = 2.5f;
    }
    ImGui::SameLine();
    if (ImGui::Button(LOCTEXT("RG_ResetDefault", "恢复默认管线").ToString().c_str()))
    {
        Pipeline.ResetDefaultGraph();
        InOutInspect.Clear();
        StatusToast = "已恢复默认管线";
        StatusToastTimer = 2.5f;
    }
    ImGui::SameLine();
    if (ImGui::Button(LOCTEXT("RG_ResetView", "重置视图").ToString().c_str()))
    {
        ResetView();
    }
    ImGui::SameLine();
    ImGui::TextDisabled("|");
    ImGui::SameLine();
    auto& TopGraph = Pipeline.GetGraphAsset();
    const ERenderPipelineMode TopMode = TopGraph.GetPipelineMode();
    const bool bRasterMode = (TopMode == ERenderPipelineMode::Rasterization);
    if (bRasterMode) ImGui::PushStyleColor(ImGuiCol_Button, ImVec4(0.18f, 0.45f, 0.68f, 1.0f));
    if (ImGui::Button("光栅化管线"))
    {
        if (!bRasterMode)
        {
            TopGraph.SetPipelineMode(ERenderPipelineMode::Rasterization);
            Pipeline.ResetHistoryResources();
            InOutInspect.Clear();
            SelectedStageId = "Visibility";
            ResetView();
            StatusToast = "已切换至光栅化管线";
            StatusToastTimer = 2.5f;
        }
    }
    if (bRasterMode) ImGui::PopStyleColor();
    ImGui::SameLine();
    if (!bRasterMode) ImGui::PushStyleColor(ImGuiCol_Button, ImVec4(0.68f, 0.36f, 0.14f, 1.0f));
    if (ImGui::Button("纯光追管线"))
    {
        if (bRasterMode)
        {
            TopGraph.SetPipelineMode(ERenderPipelineMode::RayTracing);
            Pipeline.ResetHistoryResources();
            InOutInspect.Clear();
            SelectedStageId = "RayTracingCore";
            ResetView();
            StatusToast = "已切换至光追管线（光追核心 + 大气/半透明/粒子/后处理）";
            StatusToastTimer = 2.5f;
        }
    }
    if (!bRasterMode) ImGui::PopStyleColor();
    ImGui::SameLine();
    ImGui::TextDisabled("|");
    ImGui::SameLine();
    const bool bStageActive = (ViewMode == ERenderGraphViewMode::StageView);
    if (bStageActive) ImGui::PushStyleColor(ImGuiCol_Button, ImVec4(0.18f, 0.45f, 0.68f, 1.0f));
    if (ImGui::Button(LOCTEXT("RG_ViewStage", "阶段拓扑").ToString().c_str()))
    {
        ViewMode = ERenderGraphViewMode::StageView;
    }
    if (bStageActive) ImGui::PopStyleColor();
    ImGui::SameLine();
    const bool bDAGActive = (ViewMode == ERenderGraphViewMode::LiveCompiledDAG);
    if (bDAGActive) ImGui::PushStyleColor(ImGuiCol_Button, ImVec4(0.18f, 0.56f, 0.42f, 1.0f));
    if (ImGui::Button(LOCTEXT("RG_ViewLiveDAG", "实时 RDG DAG").ToString().c_str()))
    {
        ViewMode = ERenderGraphViewMode::LiveCompiledDAG;
    }
    if (bDAGActive) ImGui::PopStyleColor();
    ImGui::SameLine();
    if (ViewMode == ERenderGraphViewMode::StageView)
    {
        ImGui::TextDisabled("  右键节点切换实现 | Ctrl+悬停查看详情 | 点击青色圆点预览输出");
    }
    else
    {
        const FRDGCompiledGraphSnapshot Snap = Pipeline.GetLatestCompiledGraph();
        ImGui::TextDisabled("  %s: %u | %s: %u | 滚轮缩放 / 中键平移 / 悬停查看读写资源",
            LOCTEXT("Profiler_ActivePasses", "活跃 RDG Pass").ToString().c_str(), Snap.ActivePassCount,
            LOCTEXT("Profiler_CulledPasses", "裁剪 Pass").ToString().c_str(), Snap.CulledPassCount);
    }
    if (StatusToastTimer > 0.0f)
    {
        StatusToastTimer -= ImGui::GetIO().DeltaTime;
        ImGui::SameLine();
        ImGui::TextColored(ImVec4(0.35f, 0.92f, 0.55f, 1.0f), "  [%s]", StatusToast.c_str());
    }

    const ImVec2 CanvasP0 = ImGui::GetCursorScreenPos();
    ImVec2 CanvasSize = ImGui::GetContentRegionAvail();
    if (CanvasSize.x < 50.0f) CanvasSize.x = 50.0f;
    if (CanvasSize.y < 50.0f) CanvasSize.y = 50.0f;
    const ImVec2 CanvasP1(CanvasP0.x + CanvasSize.x, CanvasP0.y + CanvasSize.y);

    ImDrawList* DL = ImGui::GetWindowDrawList();
    DL->AddRectFilled(CanvasP0, CanvasP1, IM_COL32(22, 24, 29, 255));
    DL->PushClipRect(CanvasP0, CanvasP1, true);

    // Background grid
    const float GridStep = 40.0f * Zoom;
    if (GridStep >= 8.0f)
    {
        for (float X = std::fmod(PanOffset.X, GridStep); X < CanvasSize.x; X += GridStep)
            DL->AddLine(ImVec2(CanvasP0.x + X, CanvasP0.y), ImVec2(CanvasP0.x + X, CanvasP1.y), IM_COL32(42, 46, 54, 140));
        for (float Y = std::fmod(PanOffset.Y, GridStep); Y < CanvasSize.y; Y += GridStep)
            DL->AddLine(ImVec2(CanvasP0.x, CanvasP0.y + Y), ImVec2(CanvasP1.x, CanvasP0.y + Y), IM_COL32(42, 46, 54, 140));
    }

    ImGui::InvisibleButton("##RGCanvas", CanvasSize,
        ImGuiButtonFlags_MouseButtonLeft | ImGuiButtonFlags_MouseButtonRight | ImGuiButtonFlags_MouseButtonMiddle);
    const bool bCanvasHovered = ImGui::IsItemHovered();
    const ImGuiIO& IO = ImGui::GetIO();

    if (bCanvasHovered && std::abs(IO.MouseWheel) > 0.0f)
    {
        Zoom = std::clamp(Zoom + IO.MouseWheel * 0.08f, 0.35f, 1.5f);
    }
    if (bCanvasHovered && (ImGui::IsMouseDragging(ImGuiMouseButton_Middle) || (IO.KeyAlt && ImGui::IsMouseDragging(ImGuiMouseButton_Left))))
    {
        PanOffset.X += IO.MouseDelta.x;
        PanOffset.Y += IO.MouseDelta.y;
    }

    if (ViewMode == ERenderGraphViewMode::LiveCompiledDAG)
    {
        DrawLiveCompiledDAG(Pipeline, DL, CanvasP0, CanvasSize, bCanvasHovered);
        DL->PopClipRect();
        ImGui::End();
        return;
    }

    auto& Graph = Pipeline.GetGraphAsset();
    const ERenderPipelineMode ActiveMode = Graph.GetPipelineMode();
    const auto& AllSlots = FRenderStageRegistry::Get().GetAllStageSlots();
    TArray<FRenderStageSlot> FilteredSlots;
    for (const auto& S : AllSlots)
    {
        if (IsStageActiveInMode(S.Domain, ActiveMode))
        {
            FilteredSlots.push_back(S);
        }
    }
    const auto& Slots = FilteredSlots;
    const TArray<FString> PublishedPins = Pipeline.GetPublishedPinNames();
    const float DpiScale = std::max(1.0f, ImGui::GetFontSize() / 16.0f);
    const float Scale = DpiScale * Zoom;
    const float NodeW = 212.0f;
    const float NodeBaseH = 92.0f;

    TMap<FString, const FStageRuntimeStats*> StatMap;
    for (const auto& S : Stats) StatMap[S.StageId] = &S;

    auto GetStageLayoutPos = [&](const FString& StageId, float& OutX, float& OutY)
    {
        if (ActiveMode == ERenderPipelineMode::RayTracing)
        {
            auto It = RayTracingNodePos.find(StageId);
            if (It == RayTracingNodePos.end())
            {
                FVec2 Def{ 40.0f, 120.0f };
                if (StageId == "SkeletalSkinning")             Def = { 40.0f,  180.0f };
                else if (StageId == "DeferredDecal")           Def = { 40.0f,  340.0f };
                else if (StageId == "RayTracingCore")          Def = { 320.0f, 200.0f };
                else if (StageId == "RayTracingAccumulation")  Def = { 620.0f, 200.0f };
                else if (StageId == "RayTracingDenoiser")      Def = { 920.0f, 200.0f };
                else if (StageId == "SkyAndCloud")             Def = { 1220.0f, 100.0f };
                else if (StageId == "Translucency")            Def = { 1220.0f, 240.0f };
                else if (StageId == "ParticleAndBillboard")    Def = { 1220.0f, 380.0f };
                else if (StageId == "PostProcess")             Def = { 1520.0f, 200.0f };
                It = RayTracingNodePos.emplace(StageId, Def).first;
            }
            OutX = It->second.X;
            OutY = It->second.Y;
            return;
        }
        Graph.GetStagePos(StageId, OutX, OutY);
    };

    auto GetNodeRect = [&](const FString& StageId, const FRenderPass* Pass) -> std::pair<ImVec2, ImVec2>
    {
        float GX = 60.0f, GY = 60.0f;
        GetStageLayoutPos(StageId, GX, GY);
        const size_t OutCount = (Pass && !Pass->GetDesc().bIsNullImplementation) ? Pass->GetDesc().Outputs.size() : 0;
        const float H = NodeBaseH + static_cast<float>(std::min<size_t>(OutCount, 6)) * 19.0f;
        const ImVec2 Min(CanvasP0.x + PanOffset.X + GX * Scale, CanvasP0.y + PanOffset.Y + GY * Scale);
        const ImVec2 Max(Min.x + NodeW * Scale, Min.y + H * Scale);
        return { Min, Max };
    };

    // Separate pipeline-domain topology edges (Rasterization vs Standalone Pure RayTracing)
    static const FStageEdge GRasterEdges[] = {
        { "SkeletalSkinning",   "Visibility",           false },
        { "SkeletalSkinning",   "Shadow",               false },
        { "Visibility",         "DeferredDecal",        false },
        { "DeferredDecal",      "DeferredLighting",     false },
        { "Shadow",             "DeferredLighting",     false },
        { "DeferredDecal",      "GlobalIllumination",   false },
        { "Shadow",             "GlobalIllumination",   false },
        { "DeferredLighting",   "LightingComposite",    false },
        { "GlobalIllumination", "GIDenoiser",           false },
        { "GIDenoiser",         "LightingComposite",    false },
        { "LightingComposite",  "SkyAndCloud",          false },
        { "SkyAndCloud",        "Translucency",         false },
        { "Translucency",       "ParticleAndBillboard", false },
        { "ParticleAndBillboard","TemporalAA",          false },
        { "TemporalAA",          "PostProcess",         false },
        { "Visibility",          "TemporalAA",          true  },
        { "DeferredLighting",   "Translucency",         true  },
        { "GIDenoiser",         "Translucency",         true  },
        { "DeferredLighting",   "ParticleAndBillboard", true  }
    };
    static const FStageEdge GRayTracingEdges[] = {
        { "SkeletalSkinning",       "RayTracingCore",         false },
        { "DeferredDecal",          "RayTracingCore",         true  },
        { "RayTracingCore",         "RayTracingAccumulation", false },
        { "RayTracingAccumulation", "RayTracingDenoiser",     false },
        { "RayTracingCore",         "RayTracingDenoiser",     true  },
        { "RayTracingDenoiser",     "SkyAndCloud",            false },
        { "SkyAndCloud",            "Translucency",           false },
        { "Translucency",           "ParticleAndBillboard",   false },
        { "ParticleAndBillboard",   "PostProcess",            false },
        { "RayTracingCore",         "SkyAndCloud",            true  },
        { "RayTracingCore",         "Translucency",           true  },
        { "RayTracingCore",         "ParticleAndBillboard",   true  }
    };

    const FStageEdge* EdgePtr = (ActiveMode == ERenderPipelineMode::RayTracing) ? GRayTracingEdges : GRasterEdges;
    const size_t EdgeCount = (ActiveMode == ERenderPipelineMode::RayTracing)
        ? (sizeof(GRayTracingEdges) / sizeof(GRayTracingEdges[0]))
        : (sizeof(GRasterEdges) / sizeof(GRasterEdges[0]));

    for (size_t ei = 0; ei < EdgeCount; ++ei)
    {
        const auto& Edge = EdgePtr[ei];
        const FRenderPass* FromP = Pipeline.GetActivePass(Edge.FromStage);
        const FRenderPass* ToP   = Pipeline.GetActivePass(Edge.ToStage);
        const auto [A0, A1] = GetNodeRect(Edge.FromStage, FromP);
        const auto [B0, B1] = GetNodeRect(Edge.ToStage, ToP);
        const ImVec2 P0(A1.x, (A0.y + A1.y) * 0.5f);
        const ImVec2 P3(B0.x, (B0.y + B1.y) * 0.5f);
        const float Span = std::max(45.0f * Scale, std::abs(P3.x - P0.x) * 0.48f);
        const ImVec2 P1(P0.x + Span, P0.y);
        const ImVec2 P2(P3.x - Span, P3.y);

        const bool bFromNull = !FromP || FromP->GetDesc().bIsNullImplementation;
        const bool bToNull   = !ToP || ToP->GetDesc().bIsNullImplementation;
        const ImU32 LineCol = Edge.bDashed
            ? IM_COL32(95, 165, 220, (bFromNull || bToNull) ? 75 : 170)
            : IM_COL32(150, 165, 190, (bFromNull || bToNull) ? 85 : 210);

        if (Edge.bDashed)
            DrawDashedBezier(DL, P0, P1, P2, P3, LineCol, 1.8f);
        else
            DL->AddBezierCubic(P0, P1, P2, P3, LineCol, 2.2f);
    }

    // Draw stage nodes
    const FRenderStageSlot* HoveredSlotForTooltip = nullptr;
    const FRenderPass* HoveredPassForTooltip = nullptr;
    const FStageRuntimeStats* HoveredStatForTooltip = nullptr;

    for (const auto& Slot : Slots)
    {
        const FRenderPass* Pass = Pipeline.GetActivePass(Slot.StageId);
        const FStageRuntimeStats* Stat = StatMap.count(Slot.StageId) ? StatMap[Slot.StageId] : nullptr;
        const bool bIsNull = !Pass || Pass->GetDesc().bIsNullImplementation;
        const auto [N0, N1] = GetNodeRect(Slot.StageId, Pass);

        const bool bNodeHovered = bCanvasHovered &&
            IO.MousePos.x >= N0.x && IO.MousePos.x <= N1.x &&
            IO.MousePos.y >= N0.y && IO.MousePos.y <= N1.y;

        // Body & header
        const float HeaderH = 26.0f * Scale;
        const ImU32 BodyCol = bIsNull ? IM_COL32(34, 37, 43, 175) : IM_COL32(40, 44, 52, 245);
        DL->AddRectFilled(N0, N1, BodyCol, 6.0f * Scale);
        DL->AddRectFilled(N0, ImVec2(N1.x, N0.y + HeaderH), StageHeaderColor(Slot.StageId, bIsNull), 6.0f * Scale, ImDrawFlags_RoundCornersTop);

        const bool bSelected = (Slot.StageId == SelectedStageId);
        if (bIsNull)
        {
            DrawDashedRect(DL, N0, N1, bSelected ? IM_COL32(255, 205, 75, 255) : (bNodeHovered ? IM_COL32(180, 190, 205, 220) : IM_COL32(115, 122, 134, 180)), 6.0f * Scale, bSelected ? 2.4f : 1.5f);
        }
        else
        {
            const ImU32 BorderCol = bSelected
                ? IM_COL32(255, 205, 75, 255)
                : (bNodeHovered ? IM_COL32(95, 215, 255, 255) : IM_COL32(92, 102, 118, 220));
            DL->AddRect(N0, N1, BorderCol, 6.0f * Scale, 0, bSelected ? 2.6f : (bNodeHovered ? 2.2f : 1.3f));
        }

        const float FontSize = std::max(11.0f, 14.0f * Scale);
        const ImU32 TitleCol = bIsNull ? IM_COL32(175, 180, 188, 220) : IM_COL32(242, 245, 250, 255);
        DL->AddText(nullptr, FontSize, ImVec2(N0.x + 8.0f * Scale, N0.y + 6.0f * Scale), TitleCol, Slot.DisplayName.ToString().c_str());

        if (bIsNull)
        {
            DL->AddText(nullptr, FontSize * 0.88f, ImVec2(N0.x + 8.0f * Scale, N0.y + HeaderH + 10.0f * Scale),
                IM_COL32(150, 156, 166, 210), LOCTEXT("RG_DisabledBadge", "[空实现 / 已关闭]").ToString().c_str());
            DL->AddText(nullptr, FontSize * 0.82f, ImVec2(N0.x + 8.0f * Scale, N0.y + HeaderH + 30.0f * Scale),
                IM_COL32(128, 134, 144, 200), "0.00 ms | VRAM: 0 B");
        }
        else
        {
            const auto FP = Pass->GetMemoryFootprint(ViewportSize);
            const float GpuMs = Stat ? Stat->GpuTimeMs : 0.0f;
            char StatLine[128]{};
            std::snprintf(StatLine, sizeof(StatLine), "%.2f ms | VRAM: %s", GpuMs, FormatBytes(FP.GpuPersistentBytes).c_str());
            DL->AddText(nullptr, FontSize * 0.84f, ImVec2(N0.x + 8.0f * Scale, N0.y + HeaderH + 7.0f * Scale),
                IM_COL32(155, 225, 185, 255), StatLine);

            DL->AddText(nullptr, FontSize * 0.80f, ImVec2(N0.x + 8.0f * Scale, N0.y + HeaderH + 25.0f * Scale),
                IM_COL32(190, 198, 210, 230), Pass->GetDesc().TypeName.c_str());

            // Draw inspectable output pins along right edge
            const auto& Outs = Pass->GetDesc().Outputs;
            for (size_t i = 0; i < std::min<size_t>(Outs.size(), 6); ++i)
            {
                const auto& Pin = Outs[i];
                const float PinY = N0.y + HeaderH + (48.0f + static_cast<float>(i) * 19.0f) * Scale;
                const ImVec2 PinPos(N1.x, PinY);
                const bool bInspectable = IsInspectablePin(Pin.Name) ||
                    std::find(PublishedPins.begin(), PublishedPins.end(), Pin.Name) != PublishedPins.end();
                const bool bActivePin = InOutInspect.PinName == Pin.Name;
                const float PinR = 5.5f * Scale;

                const float Dx = IO.MousePos.x - PinPos.x;
                const float Dy = IO.MousePos.y - PinPos.y;
                const bool bPinHovered = bCanvasHovered && (Dx * Dx + Dy * Dy <= (PinR + 6.0f) * (PinR + 6.0f));

                const ImU32 PinFill = bActivePin
                    ? IM_COL32(0, 240, 255, 255)
                    : (bInspectable ? (bPinHovered ? IM_COL32(120, 230, 255, 255) : IM_COL32(60, 185, 225, 255)) : IM_COL32(115, 125, 138, 220));
                DL->AddCircleFilled(PinPos, PinR, PinFill);
                DL->AddCircle(PinPos, PinR, IM_COL32(20, 24, 30, 255), 0, 1.2f);
                DL->AddText(nullptr, FontSize * 0.78f, ImVec2(N0.x + 12.0f * Scale, PinY - FontSize * 0.42f),
                    bActivePin ? IM_COL32(60, 245, 255, 255) : IM_COL32(180, 190, 204, 230),
                    Pin.Name.c_str());

                if (bInspectable && bPinHovered && ImGui::IsMouseClicked(ImGuiMouseButton_Left))
                {
                    if (bActivePin)
                    {
                        InOutInspect.Clear();
                    }
                    else
                    {
                        InOutInspect.PinName = Pin.Name;
                        InOutInspect.Mode = PinNameToInspectMode(Pin.Name);
                    }
                }
            }
        }

        // Interaction: right-click context menu, left-drag node position, Ctrl+hover tooltip
        if (bNodeHovered)
        {
            if (IO.KeyCtrl)
            {
                HoveredSlotForTooltip = &Slot;
                HoveredPassForTooltip = Pass;
                HoveredStatForTooltip = Stat;
            }
            if (ImGui::IsMouseClicked(ImGuiMouseButton_Right))
            {
                SelectedStageId = Slot.StageId;
                bStageJustClicked = true;
                ContextMenuStageId = Slot.StageId;
                ImGui::OpenPopup("##StageContextMenu");
            }
            if (!IO.KeyAlt && ImGui::IsMouseClicked(ImGuiMouseButton_Left) && DraggingStageId.empty())
            {
                SelectedStageId = Slot.StageId;
                bStageJustClicked = true;
                DraggingStageId = Slot.StageId;
            }
        }
    }

    // Handle node dragging
    if (!DraggingStageId.empty())
    {
        if (ImGui::IsMouseDown(ImGuiMouseButton_Left))
        {
            if (ActiveMode == ERenderPipelineMode::RayTracing)
            {
                auto& Pos = RayTracingNodePos[DraggingStageId];
                Pos.X += IO.MouseDelta.x / Scale;
                Pos.Y += IO.MouseDelta.y / Scale;
            }
            else
            {
                float GX = 60.0f, GY = 60.0f;
                if (Graph.GetStagePos(DraggingStageId, GX, GY))
                {
                    Graph.SetStagePos(DraggingStageId, GX + IO.MouseDelta.x / Scale, GY + IO.MouseDelta.y / Scale);
                }
            }
        }
        else
        {
            DraggingStageId.clear();
        }
    }

    DL->PopClipRect();

    // Right-click popup to hot-swap stage implementation or disable to NullRenderPass
    if (ImGui::BeginPopup("##StageContextMenu"))
    {
        const FRenderStageSlot* Slot = FRenderStageRegistry::Get().FindStageSlot(ContextMenuStageId);
        if (Slot)
        {
            const FString CurrentImpl = Graph.GetStageImpl(Slot->StageId, "NullRenderPass");
            ImGui::TextDisabled("%s — %s", Slot->DisplayName.ToString().c_str(), LOCTEXT("RG_SwitchImpl", "切换阶段实现").ToString().c_str());
            ImGui::Separator();

            for (const auto& ImplName : Slot->AvailablePassTypeNames)
            {
                const FRenderPass* P = Pipeline.GetPassByTypeName(Slot->StageId, ImplName);
                const FString Label = P ? (P->GetDesc().DisplayName.ToString() + " (" + ImplName + ")") : ImplName;
                const bool bSelected = (CurrentImpl == ImplName);
                if (ImGui::MenuItem(Label.c_str(), nullptr, bSelected))
                {
                    Graph.SetStageImpl(Slot->StageId, ImplName);
                    StatusToast = "已切换: " + Slot->DisplayName.ToString() + " -> " + ImplName;
                    StatusToastTimer = 2.5f;
                }
            }

            if (Slot->bAllowNullImplementation)
            {
                if (!Slot->AvailablePassTypeNames.empty()) ImGui::Separator();
                const bool bSelected = (CurrentImpl == "NullRenderPass");
                if (ImGui::MenuItem(LOCTEXT("Stage_NullPass", "空实现 (关闭 / 零开销直通)").ToString().c_str(), nullptr, bSelected))
                {
                    Graph.SetStageImpl(Slot->StageId, "NullRenderPass");
                    StatusToast = "已关闭阶段: " + Slot->DisplayName.ToString();
                    StatusToastTimer = 2.5f;
                }
            }
        }
        ImGui::EndPopup();
    }

    // Ctrl + Hover detailed tooltip
    if (HoveredSlotForTooltip && HoveredPassForTooltip)
    {
        DrawCtrlHoverTooltip(*HoveredSlotForTooltip, HoveredPassForTooltip, HoveredStatForTooltip, ViewportSize);
    }

    ImGui::End();
}

void SRenderGraphEditor::DrawLiveCompiledDAG(
    FRenderPipeline& Pipeline,
    ImDrawList* DL,
    const ImVec2& CanvasP0,
    const ImVec2& CanvasSize,
    bool bCanvasHovered)
{
    (void)CanvasSize;
    const FRDGCompiledGraphSnapshot Snap = Pipeline.GetLatestCompiledGraph();
    if (Snap.Passes.empty())
    {
        DL->AddText(ImVec2(CanvasP0.x + 24.0f, CanvasP0.y + 24.0f),
            IM_COL32(180, 186, 198, 220),
            LOCTEXT("RG_NoDAGSnapshot", "暂无已编译的 RDG DAG 快照，请等待渲染帧执行。").ToString().c_str());
        return;
    }

    const size_t Count = Snap.Passes.size();
    TArray<uint32> Column(Count, 0);
    for (size_t i = 0; i < Count; ++i)
    {
        uint32 Col = 0;
        for (uint32 Dep : Snap.Passes[i].DependsOnPasses)
        {
            if (Dep < i)
            {
                Col = std::max(Col, Column[Dep] + 1u);
            }
        }
        Column[i] = Col;
    }

    TArray<uint32> RowInCol(Count, 0);
    TMap<uint32, uint32> ColCounts;
    for (size_t i = 0; i < Count; ++i)
    {
        RowInCol[i] = ColCounts[Column[i]]++;
    }

    const ImGuiIO& IO = ImGui::GetIO();
    const float DpiScale = std::max(1.0f, ImGui::GetFontSize() / 16.0f);
    const float Scale = DpiScale * Zoom;
    const float NodeW = 216.0f;
    const float NodeH = 66.0f;
    const float ColGap = 266.0f;
    const float RowGap = 86.0f;

    auto GetRect = [&](size_t Idx) -> std::pair<ImVec2, ImVec2>
    {
        const float X = CanvasP0.x + PanOffset.X + static_cast<float>(Column[Idx]) * ColGap * Scale;
        const float Y = CanvasP0.y + PanOffset.Y + static_cast<float>(RowInCol[Idx]) * RowGap * Scale;
        return { ImVec2(X, Y), ImVec2(X + NodeW * Scale, Y + NodeH * Scale) };
    };

    // Draw dependency edges
    for (size_t i = 0; i < Count; ++i)
    {
        const auto& Node = Snap.Passes[i];
        const auto [B0, B1] = GetRect(i);
        const ImVec2 P3(B0.x, (B0.y + B1.y) * 0.5f);
        for (uint32 Dep : Node.DependsOnPasses)
        {
            if (Dep >= Count) continue;
            const auto [A0, A1] = GetRect(Dep);
            const ImVec2 P0(A1.x, (A0.y + A1.y) * 0.5f);
            const float Span = std::max(36.0f * Scale, std::abs(P3.x - P0.x) * 0.45f);
            const ImU32 LineCol = (Node.bCulled || Snap.Passes[Dep].bCulled)
                ? IM_COL32(105, 112, 122, 100)
                : IM_COL32(115, 200, 175, 190);
            DL->AddBezierCubic(P0, ImVec2(P0.x + Span, P0.y), ImVec2(P3.x - Span, P3.y), P3, LineCol, 1.8f);
        }
    }

    // Draw pass nodes
    const FRDGCompiledPassNode* HoveredNode = nullptr;
    const float FontSize = std::max(10.5f, 13.0f * Scale);
    for (size_t i = 0; i < Count; ++i)
    {
        const auto& Node = Snap.Passes[i];
        const auto [N0, N1] = GetRect(i);
        const bool bHovered = bCanvasHovered &&
            IO.MousePos.x >= N0.x && IO.MousePos.x <= N1.x &&
            IO.MousePos.y >= N0.y && IO.MousePos.y <= N1.y;

        const ImU32 BodyCol = Node.bCulled ? IM_COL32(34, 36, 40, 165) : IM_COL32(38, 44, 52, 245);
        const ImU32 HeaderCol = Node.bCulled ? IM_COL32(78, 82, 90, 180) : IM_COL32(42, 136, 116, 255);
        const float HeaderH = 22.0f * Scale;

        DL->AddRectFilled(N0, N1, BodyCol, 5.0f * Scale);
        DL->AddRectFilled(N0, ImVec2(N1.x, N0.y + HeaderH), HeaderCol, 5.0f * Scale, ImDrawFlags_RoundCornersTop);
        if (Node.bCulled)
        {
            DrawDashedRect(DL, N0, N1, bHovered ? IM_COL32(210, 185, 120, 220) : IM_COL32(120, 126, 136, 180), 5.0f * Scale, 1.4f);
        }
        else
        {
            DL->AddRect(N0, N1, bHovered ? IM_COL32(95, 225, 255, 255) : IM_COL32(84, 102, 116, 220), 5.0f * Scale, 0, bHovered ? 2.0f : 1.2f);
        }

        DL->AddText(nullptr, FontSize * 0.90f, ImVec2(N0.x + 7.0f * Scale, N0.y + 4.0f * Scale),
            IM_COL32(240, 244, 248, 255), Node.Name.c_str());

        const float GpuMs = (GDynamicRHI && !Node.bCulled) ? GDynamicRHI->GetPassGpuTimeMs(Node.Name) : 0.0f;
        char SubLine[128]{};
        if (Node.bCulled)
        {
            std::snprintf(SubLine, sizeof(SubLine), "[%s] R:%zu W:%zu",
                LOCTEXT("RG_CulledBadge", "已裁剪").ToString().c_str(),
                Node.ReadResources.size(), Node.WriteResources.size());
        }
        else
        {
            std::snprintf(SubLine, sizeof(SubLine), "%.3f ms | R:%zu W:%zu",
                GpuMs, Node.ReadResources.size(), Node.WriteResources.size());
        }
        DL->AddText(nullptr, FontSize * 0.80f, ImVec2(N0.x + 7.0f * Scale, N0.y + HeaderH + 6.0f * Scale),
            Node.bCulled ? IM_COL32(165, 168, 176, 210) : IM_COL32(158, 228, 190, 255), SubLine);

        if (bHovered)
        {
            HoveredNode = &Node;
        }
    }

    if (HoveredNode)
    {
        ImGui::BeginTooltip();
        ImGui::TextColored(HoveredNode->bCulled ? ImVec4(0.75f, 0.78f, 0.82f, 1.0f) : ImVec4(0.40f, 0.90f, 0.78f, 1.0f),
            "%s (#%u)%s", HoveredNode->Name.c_str(), HoveredNode->PassIndex,
            HoveredNode->bCulled ? " [已裁剪]" : "");
        ImGui::Separator();
        if (!HoveredNode->ReadResources.empty())
        {
            ImGui::TextColored(ImVec4(0.55f, 0.88f, 0.65f, 1.0f), "读取资源:");
            for (const auto& R : HoveredNode->ReadResources) ImGui::BulletText("%s", R.c_str());
        }
        if (!HoveredNode->WriteResources.empty())
        {
            ImGui::TextColored(ImVec4(0.45f, 0.82f, 1.0f, 1.0f), "写入资源:");
            for (const auto& W : HoveredNode->WriteResources) ImGui::BulletText("%s", W.c_str());
        }
        ImGui::EndTooltip();
    }
}
