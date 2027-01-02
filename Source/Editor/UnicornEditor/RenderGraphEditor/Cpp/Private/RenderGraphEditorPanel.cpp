#include "RenderGraphEditorPanel.h"
#include "EditorUiStyle.h"
#include "EditorUiWidgets.h"
#include "DynamicRHI.h"
#include "DLSSContext.h"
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
        return EditorUI::UiStageColor(StageId, bIsNull);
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

    struct FStagePreviewOption
    {
        const char* Label;
        const char* PinName;
        EPinInspectMode Mode;
    };

    TArray<FStagePreviewOption> GetStagePreviewOptions(const FString& StageId, const FRenderPass* Pass)
    {
        TArray<FStagePreviewOption> Out;
        if (StageId == "Visibility" || StageId == "DeferredDecal")
        {
            Out.push_back({ "GBuffer: 基础色 (Albedo)", "Albedo", EPinInspectMode::Albedo });
            Out.push_back({ "GBuffer: 金属度 (Metallic)", "Metallic", EPinInspectMode::Metallic });
            Out.push_back({ "GBuffer: 世界法线 (WorldNormal)", "WorldNormal", EPinInspectMode::WorldNormal });
            Out.push_back({ "GBuffer: 粗糙度 (Roughness)", "Roughness", EPinInspectMode::Roughness });
            if (StageId == "Visibility")
            {
                Out.push_back({ "GBuffer: 自发光 (Emissive)", "Emissive", EPinInspectMode::HDRACES });
                Out.push_back({ "GBuffer: 环境遮蔽 (AO)", "AmbientOcclusion", EPinInspectMode::AmbientOcclusion });
                Out.push_back({ "场景深度 (SceneDepth)", "SceneDepth", EPinInspectMode::SceneDepth });
                Out.push_back({ "运动向量 (MotionVector)", "MotionVector", EPinInspectMode::MotionVector });
                Out.push_back({ "Hi-Z 深度金字塔 (HiZPyramid)", "HiZPyramid", EPinInspectMode::HiZPyramid });
            }
        }
        else if (StageId == "Shadow")
        {
            Out.push_back({ "级联阴影图集 (ShadowAtlas)", "ShadowAtlas", EPinInspectMode::ShadowAtlas });
        }
        else if (StageId == "DeferredLighting")
        {
            Out.push_back({ "直接光照 HDR (SceneColorHDR)", "SceneColorHDR", EPinInspectMode::HDRACES });
        }
        else if (StageId == "GlobalIllumination")
        {
            const FString Impl = Pass ? Pass->GetDesc().TypeName : "";
            if (Impl == "DDGIPass")
            {
                Out.push_back({ "DDGI 辐照度 (DDGIIrradiance)", "DDGIIrradiance", EPinInspectMode::HDRACES });
                Out.push_back({ "DDGI 探针图集 (DDGIAtlas)", "DDGIAtlas", EPinInspectMode::HDRACES });
            }
            else if (Impl == "HybridGIPass")
            {
                Out.push_back({ "全局光照辐照度 (GIIrradiance)", "GIIrradiance", EPinInspectMode::HDRACES });
                Out.push_back({ "SSGI 降噪输出 (SSGIIrradiance)", "SSGIIrradiance", EPinInspectMode::HDRACES });
                Out.push_back({ "DDGI 辐照度 (DDGIIrradiance)", "DDGIIrradiance", EPinInspectMode::HDRACES });
                Out.push_back({ "DDGI 探针图集 (DDGIAtlas)", "DDGIAtlas", EPinInspectMode::HDRACES });
            }
            else
            {
                Out.push_back({ "全局光照辐照度 (GIIrradiance)", "GIIrradiance", EPinInspectMode::HDRACES });
                Out.push_back({ "SSGI / ReSTIR 输出 (SSGIIrradiance)", "SSGIIrradiance", EPinInspectMode::HDRACES });
            }
        }
        else if (StageId == "GIDenoiser")
        {
            Out.push_back({ "降噪后 GI (SSGIIrradiance)", "SSGIIrradiance", EPinInspectMode::HDRACES });
            Out.push_back({ "全局光照辐照度 (GIIrradiance)", "GIIrradiance", EPinInspectMode::HDRACES });
        }
        else if (StageId == "SpecularReflection")
        {
            Out.push_back({ "镜面反射 HDR (SpecularReflectionHDR)", "SpecularReflectionHDR", EPinInspectMode::HDRACES });
        }
        else if (StageId == "LightingComposite")
        {
            Out.push_back({ "光照合成 HDR (CompositeHDR)", "CompositeHDR", EPinInspectMode::HDRACES });
        }
        else if (StageId == "SkyAndCloud")
        {
            Out.push_back({ "大气与体积云 HDR (SkyAndCloudHDR)", "SkyAndCloudHDR", EPinInspectMode::HDRACES });
        }
        else if (StageId == "Translucency")
        {
            Out.push_back({ "半透明合成 HDR (TranslucentHDR)", "TranslucentHDR", EPinInspectMode::HDRACES });
        }
        else if (StageId == "ParticleAndBillboard")
        {
            Out.push_back({ "粒子与公告牌 HDR (ParticleHDR)", "ParticleHDR", EPinInspectMode::HDRACES });
        }
        else if (StageId == "TemporalAA")
        {
            Out.push_back({ "TAA / 超分输出 HDR (TemporalAAHDR)", "TemporalAAHDR", EPinInspectMode::HDRACES });
        }
        else if (StageId == "AccumulationDoF")
        {
            Out.push_back({ "景深输出 HDR (DoFHDR)", "DoFHDR", EPinInspectMode::HDRACES });
        }
        else if (StageId == "SPDBloom")
        {
            Out.push_back({ "SPD 泛光图 (BloomHDR)", "BloomHDR", EPinInspectMode::HDRACES });
        }
        else if (StageId == "RayTracingCore")
        {
            Out.push_back({ "单帧光追输出 (PathTracingHDR)", "PathTracingHDR", EPinInspectMode::HDRACES });
            Out.push_back({ "光追引导: 基础色 (PTGuideAlbedo)", "PTGuideAlbedo", EPinInspectMode::Albedo });
            Out.push_back({ "光追引导: 世界法线 (PTGuideNormalDepth)", "PTGuideNormalDepth", EPinInspectMode::WorldNormal });
            Out.push_back({ "光追运动向量 (PTMotionVector)", "PTMotionVector", EPinInspectMode::MotionVector });
            Out.push_back({ "场景深度 (SceneDepth)", "SceneDepth", EPinInspectMode::SceneDepth });
        }
        else if (StageId == "RayTracingAccumulation")
        {
            Out.push_back({ "渐进累积输出 (AccumulatedHDR)", "AccumulatedHDR", EPinInspectMode::HDRACES });
        }
        else if (StageId == "RayTracingDenoiser")
        {
            Out.push_back({ "光追降噪输出 (DenoisedHDR)", "DenoisedHDR", EPinInspectMode::HDRACES });
        }
        return Out;
    }

    void DrawCurvedWireWithArrow(ImDrawList* DL, ImVec2 P0, ImVec2 P3, ImU32 Color, float Thickness, bool bDashed, float Scale)
    {
        const float Span = std::max(46.0f * Scale, std::abs(P3.x - P0.x) * 0.46f);
        const ImVec2 P1(P0.x + Span, P0.y);
        const ImVec2 P2(P3.x - Span, P3.y);

        if (bDashed)
        {
            constexpr int Segments = 28;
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
        else
        {
            DL->AddBezierCubic(P0, P1, P2, P3, Color, Thickness);
        }

        const float ArrowScale = std::clamp(Scale, 0.75f, 1.3f);
        const float AW = 7.0f * ArrowScale;
        const float AH = 4.0f * ArrowScale;
        DL->AddTriangleFilled(P3, ImVec2(P3.x - AW, P3.y - AH), ImVec2(P3.x - AW, P3.y + AH), Color);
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
        const auto& UiStyle = EditorUI::GetEditorUiStyle();
        const float DpiScale = std::max(1.0f, UiStyle.Scale);
        const ImU32 AccentCol = StageHeaderColor(Slot.StageId, D.bIsNullImplementation);

        ImGui::SetNextWindowSizeConstraints(
            ImVec2(460.0f * DpiScale, 0.0f),
            ImVec2(640.0f * DpiScale, 700.0f * DpiScale));
        ImGui::PushStyleColor(ImGuiCol_PopupBg, EditorUI::UiHexRGBA(0x11151E, 0.97f));
        ImGui::PushStyleColor(ImGuiCol_Border, ImGui::ColorConvertU32ToFloat4(AccentCol));
        ImGui::PushStyleVar(ImGuiStyleVar_PopupBorderSize, 1.5f);
        ImGui::PushStyleVar(ImGuiStyleVar_PopupRounding, 8.0f * DpiScale);
        ImGui::PushStyleVar(ImGuiStyleVar_WindowPadding, ImVec2(14.0f * DpiScale, 12.0f * DpiScale));
        ImGui::BeginTooltip();

        // Header: display name + stage badge + right-aligned GPU time
        if (UiStyle.Type.Heading) ImGui::PushFont(UiStyle.Type.Heading);
        ImGui::TextColored(EditorUI::UiHexRGBA(0xF1F5F9), "%s", D.DisplayName.ToString().c_str());
        if (UiStyle.Type.Heading) ImGui::PopFont();
        ImGui::SameLine();
        ImGui::TextColored(ImGui::ColorConvertU32ToFloat4(AccentCol), " [%s]", Slot.DisplayName.ToString().c_str());
        char MsBuf[48]{};
        std::snprintf(MsBuf, sizeof(MsBuf), "%s: %.2f ms", LOCTEXT("RG_GpuTime", "GPU 耗时").ToString().c_str(), GpuMs);
        ImGui::SameLine();
        ImGui::TextColored(EditorUI::UiHexRGBA(0x34D399), "  |  %s", MsBuf);
        ImGui::Separator();

        ImGui::TextColored(EditorUI::UiHexRGBA(0x94A3B8), "%s", LOCTEXT("RG_Brief", "功能简介").ToString().c_str());
        ImGui::TextWrapped("%s", D.BriefDescription.ToString().c_str());
        ImGui::Spacing();

        auto DrawPinTable = [&](const char* Title, ImU32 TitleCol, const TArray<FPassPinDesc>& Pins)
        {
            if (Pins.empty()) return;
            ImGui::TextColored(ImGui::ColorConvertU32ToFloat4(TitleCol), "%s", Title);
            if (ImGui::BeginTable(Title, 2, ImGuiTableFlags_SizingStretchProp))
            {
                ImGui::TableSetupColumn("Name", ImGuiTableColumnFlags_WidthStretch, 0.56f);
                ImGui::TableSetupColumn("Spec", ImGuiTableColumnFlags_WidthStretch, 0.44f);
                for (const auto& P : Pins)
                {
                    ImGui::TableNextRow();
                    ImGui::TableSetColumnIndex(0);
                    ImGui::Text("• %s (%s)", P.DisplayName.ToString().c_str(), P.Name.c_str());
                    ImGui::TableSetColumnIndex(1);
                    if (UiStyle.Type.Monospace) ImGui::PushFont(UiStyle.Type.Monospace);
                    ImGui::TextColored(EditorUI::UiHexRGBA(0x7DD3FC), "Texture2D | %s | %.1fx", FormatToShortName(P.Format), P.ResolutionScale);
                    if (UiStyle.Type.Monospace) ImGui::PopFont();
                }
                ImGui::EndTable();
            }
            ImGui::Spacing();
        };
        DrawPinTable(LOCTEXT("RG_Inputs", "输入端口").ToString().c_str(), EditorUI::UiHexCol32(0x34D399), D.Inputs);
        DrawPinTable(LOCTEXT("RG_Outputs", "输出端口").ToString().c_str(), EditorUI::UiHexCol32(0x60A5FA), D.Outputs);

        if (!D.PrivateResources.empty())
        {
            ImGui::TextColored(EditorUI::UiHexRGBA(0xFBBF24), "%s", LOCTEXT("RG_PrivateRes", "私有持久化资源").ToString().c_str());
            if (ImGui::BeginTable("##PrivResTbl", 2, ImGuiTableFlags_SizingStretchProp))
            {
                ImGui::TableSetupColumn("Name", ImGuiTableColumnFlags_WidthStretch, 0.56f);
                ImGui::TableSetupColumn("Mem", ImGuiTableColumnFlags_WidthStretch, 0.44f);
                for (const auto& R : D.PrivateResources)
                {
                    ImGui::TableNextRow();
                    ImGui::TableSetColumnIndex(0);
                    ImGui::Text("• %s", R.DisplayName.ToString().c_str());
                    ImGui::TableSetColumnIndex(1);
                    if (UiStyle.Type.Monospace) ImGui::PushFont(UiStyle.Type.Monospace);
                    ImGui::TextColored(EditorUI::UiHexRGBA(0xFDE68A), "RAM %s | VRAM %s",
                        FormatBytes(R.CpuMemoryBytes).c_str(), FormatBytes(R.GpuMemoryBytes).c_str());
                    if (UiStyle.Type.Monospace) ImGui::PopFont();
                }
                ImGui::EndTable();
            }
            ImGui::Spacing();
        }

        ImGui::Separator();
        if (UiStyle.Type.Monospace) ImGui::PushFont(UiStyle.Type.Monospace);
        ImGui::TextColored(EditorUI::UiHexRGBA(0x34D399), "CPU: %s", FormatBytes(FP.CpuPersistentBytes).c_str());
        ImGui::SameLine(0.0f, 18.0f * DpiScale);
        ImGui::TextColored(EditorUI::UiHexRGBA(0x60A5FA), "GPU 持久化: %s", FormatBytes(FP.GpuPersistentBytes).c_str());
        ImGui::SameLine(0.0f, 18.0f * DpiScale);
        ImGui::TextColored(EditorUI::UiHexRGBA(0x38BDF8), "临时估算: %s", FormatBytes(FP.GpuTransientEstBytes).c_str());
        if (UiStyle.Type.Monospace) ImGui::PopFont();
        ImGui::EndTooltip();
        ImGui::PopStyleVar(3);
        ImGui::PopStyleColor(2);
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
        StatusToast = "已恢复默认 20 阶段管线";
        StatusToastTimer = 2.5f;
    }
    ImGui::SameLine();
    if (ImGui::Button("预设 ▾"))
    {
        ImGui::OpenPopup("##GraphPresetMenu");
    }
    if (ImGui::BeginPopup("##GraphPresetMenu"))
    {
        const FString GraphsDir = FPaths::ContentDir() + "/Engine/RenderGraphs/";
        if (ImGui::MenuItem("Default 20 阶段 (CSM + Clustered + DLSS)"))
        {
            if (Pipeline.LoadGraphAsset(GraphsDir + "Default.ugraph"))
            {
                Pipeline.ResetHistoryResources();
                InOutInspect.Clear();
                ResetView();
                StatusToast = "已加载 Default.ugraph (20 阶段)";
                StatusToastTimer = 2.5f;
            }
        }
        if (ImGui::MenuItem("UE5.9 NextGen 20 阶段 (VSM + MegaLights + TSR)"))
        {
            if (Pipeline.LoadGraphAsset(GraphsDir + "UE59_ReSTIRGI_26Stage.ugraph"))
            {
                Pipeline.ResetHistoryResources();
                InOutInspect.Clear();
                ResetView();
                StatusToast = "已加载 UE59_ReSTIRGI_26Stage.ugraph";
                StatusToastTimer = 2.5f;
            }
        }
        if (ImGui::MenuItem("PathTracing 15 阶段 (ReSTIR PT)"))
        {
            if (Pipeline.LoadGraphAsset(GraphsDir + "PathTracing.ugraph"))
            {
                Pipeline.ResetHistoryResources();
                InOutInspect.Clear();
                SelectedStageId = "RayTracingCore";
                ResetView();
                StatusToast = "已加载 PathTracing.ugraph (15 阶段)";
                StatusToastTimer = 2.5f;
            }
        }
        ImGui::EndPopup();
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
    if (EditorUI::SegmentButton("光栅化管线", bRasterMode, 0.0f, EditorUI::UiHexCol32(0x2563EB)))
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
    ImGui::SameLine();
    if (EditorUI::SegmentButton("纯光追管线", !bRasterMode, 0.0f, EditorUI::UiHexCol32(0xEA580C)))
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
    ImGui::SameLine();
    ImGui::TextDisabled("|");
    ImGui::SameLine();
    const bool bStageActive = (ViewMode == ERenderGraphViewMode::StageView);
    if (EditorUI::SegmentButton(LOCTEXT("RG_ViewStage", "阶段拓扑").ToString().c_str(), bStageActive, 0.0f, EditorUI::UiHexCol32(0x2563EB)))
    {
        ViewMode = ERenderGraphViewMode::StageView;
    }
    ImGui::SameLine();
    const bool bDAGActive = (ViewMode == ERenderGraphViewMode::LiveCompiledDAG);
    if (EditorUI::SegmentButton(LOCTEXT("RG_ViewLiveDAG", "实时 RDG DAG").ToString().c_str(), bDAGActive, 0.0f, EditorUI::UiHexCol32(0x16A34A)))
    {
        ViewMode = ERenderGraphViewMode::LiveCompiledDAG;
    }
    ImGui::SameLine();
    if (ViewMode == ERenderGraphViewMode::StageView)
    {
        ImGui::TextDisabled("  右键节点切换实现 | Ctrl+右键切换输出预览 | Ctrl+悬停查看详情");
    }
    else
    {
        const FRDGCompiledGraphSnapshot Snap = Pipeline.GetLatestCompiledGraph();
        ImGui::TextDisabled("  %s: %u | %s: %u | 滚轮缩放 / 中键平移 / 悬停查看读写资源",
            LOCTEXT("Profiler_ActivePasses", "活跃 RDG Pass").ToString().c_str(), Snap.ActivePassCount,
            LOCTEXT("Profiler_CulledPasses", "裁剪 Pass").ToString().c_str(), Snap.CulledPassCount);
    }
    if (InOutInspect.IsActive())
    {
        ImGui::SameLine();
        const FString PillLabel = "预览: " + (InOutInspect.DisplayLabel.empty() ? InOutInspect.PinName : InOutInspect.DisplayLabel) + "  ×";
        ImGui::PushStyleColor(ImGuiCol_Button, EditorUI::UiHexRGBA(0x0E7490, 0.90f));
        if (ImGui::SmallButton(PillLabel.c_str()))
        {
            InOutInspect.Clear();
            StatusToast = "已恢复最终输出画面";
            StatusToastTimer = 2.0f;
        }
        ImGui::PopStyleColor();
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
    DL->AddRectFilled(CanvasP0, CanvasP1, EditorUI::UiHexCol32(0x0E1117));
    DL->PushClipRect(CanvasP0, CanvasP1, true);

    // Subtle obsidian dot-grid canvas matching References 1/2/3
    const float DotStep = std::max(14.0f, 24.0f * Zoom);
    const ImU32 DotCol = EditorUI::UiHexCol32(0x232A39, 195);
    const float OffX = std::fmod(PanOffset.X, DotStep);
    const float OffY = std::fmod(PanOffset.Y, DotStep);
    for (float Y = OffY; Y < CanvasSize.y; Y += DotStep)
    {
        if (Y < 0.0f) continue;
        for (float X = OffX; X < CanvasSize.x; X += DotStep)
        {
            if (X < 0.0f) continue;
            DL->AddCircleFilled(ImVec2(CanvasP0.x + X, CanvasP0.y + Y), 1.15f, DotCol, 6);
        }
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
        // Subtle bottom-left category legend matching Reference 3
    if (CanvasSize.x > 460.0f && CanvasSize.y > 180.0f)
    {
        struct FLegendItem { const char* Name; uint32 Hex; bool bHollow; };
        static const FLegendItem GLegend[] = {
            { "可见性", 0x2563EB, false }, { "阴影/光照", 0xEA580C, false },
            { "全局光照", 0x16A34A, false }, { "特效/云/透明", 0x7C3AED, false },
            { "后处理", 0x475569, false }, { "空实现", 0x475569, true }
        };
        const float LY = CanvasP1.y - 24.0f;
        float LX = CanvasP0.x + 14.0f;
        float TotalW = 16.0f;
        for (const auto& L : GLegend) TotalW += ImGui::CalcTextSize(L.Name).x * 0.85f + 26.0f;
        DL->AddRectFilled(ImVec2(CanvasP0.x + 8.0f, LY - 4.0f), ImVec2(CanvasP0.x + TotalW, CanvasP1.y - 6.0f), EditorUI::UiHexCol32(0x0E1117, 232), 5.0f);
        DL->AddRect(ImVec2(CanvasP0.x + 8.0f, LY - 4.0f), ImVec2(CanvasP0.x + TotalW, CanvasP1.y - 6.0f), EditorUI::UiHexCol32(0x262D3D, 220), 5.0f, 0, 1.0f);
        for (const auto& L : GLegend)
        {
            const ImVec2 DotP(LX + 5.0f, LY + 7.0f);
            if (L.bHollow) DL->AddCircle(DotP, 3.8f, EditorUI::UiHexCol32(L.Hex), 12, 1.2f);
            else DL->AddCircleFilled(DotP, 3.8f, EditorUI::UiHexCol32(L.Hex));
            DL->AddText(nullptr, 12.0f, ImVec2(LX + 13.0f, LY), EditorUI::UiHexCol32(0x94A3B8), L.Name);
            LX += ImGui::CalcTextSize(L.Name).x * 0.85f + 26.0f;
        }
    }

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
    const float DpiScale = std::max(1.0f, ImGui::GetFontSize() / 16.0f);
    const float Scale = DpiScale * Zoom;
    const float NodeW = 232.0f;
    const float NodeBaseH = 90.0f;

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
                if (StageId == "SkeletalSkinning")             Def = { 40.0f,   100.0f };
                else if (StageId == "DynamicWind")             Def = { 40.0f,   280.0f };
                else if (StageId == "DeferredDecal")           Def = { 40.0f,   460.0f };
                else if (StageId == "GPUSceneUpdate")          Def = { 320.0f,  200.0f };
                else if (StageId == "RayTracingCore")          Def = { 600.0f,  200.0f };
                else if (StageId == "RayTracingAccumulation")  Def = { 880.0f,  200.0f };
                else if (StageId == "RayTracingDenoiser")      Def = { 1160.0f, 200.0f };
                else if (StageId == "SkyAndCloud")             Def = { 1440.0f, 200.0f };
                else if (StageId == "ParticleSimulation")      Def = { 1440.0f, 450.0f };
                else if (StageId == "Translucency")            Def = { 1720.0f, 200.0f };
                else if (StageId == "ParticleAndBillboard")    Def = { 2000.0f, 200.0f };
                else if (StageId == "AccumulationDoF")         Def = { 2280.0f, 200.0f };
                else if (StageId == "EyeAdaptation")           Def = { 2560.0f,  80.0f };
                else if (StageId == "SPDBloom")                Def = { 2560.0f, 340.0f };
                else if (StageId == "PostProcess")             Def = { 2840.0f, 200.0f };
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
        const size_t InCount  = (Pass && !Pass->GetDesc().bIsNullImplementation) ? std::min<size_t>(Pass->GetDesc().Inputs.size(), 8) : 0;
        const size_t OutCount = (Pass && !Pass->GetDesc().bIsNullImplementation) ? std::min<size_t>(Pass->GetDesc().Outputs.size(), 8) : 0;
        const size_t PinRows  = std::max(InCount, OutCount);
        const float H = NodeBaseH + (PinRows > 0 ? (6.0f + static_cast<float>(PinRows) * 18.0f) : 0.0f);
        const ImVec2 Min(CanvasP0.x + PanOffset.X + GX * Scale, CanvasP0.y + PanOffset.Y + GY * Scale);
        const ImVec2 Max(Min.x + NodeW * Scale, Min.y + H * Scale);
        return { Min, Max };
    };

    // Separate pipeline-domain topology edges (Rasterization 20-stage vs Standalone Pure RayTracing 15-stage)
    static const FStageEdge GRasterEdges[] = {
        { "SkeletalSkinning",     "GPUSceneUpdate",       false },
        { "GPUSceneUpdate",       "Visibility",           false },
        { "GPUSceneUpdate",       "Shadow",               false },
        { "DynamicWind",          "Visibility",           true  },
        { "Visibility",           "DeferredDecal",        false },
        { "Visibility",           "GlobalIllumination",   true  },
        { "Visibility",           "SpecularReflection",   true  },
        { "Visibility",           "TemporalAA",           true  },
        { "DeferredDecal",        "DeferredLighting",     false },
        { "DeferredDecal",        "GlobalIllumination",   false },
        { "Shadow",               "DeferredLighting",     false },
        { "Shadow",               "GlobalIllumination",   false },
        { "DeferredLighting",     "GlobalIllumination",   false },
        { "DeferredLighting",     "LightingComposite",    false },
        { "GlobalIllumination",   "GIDenoiser",           false },
        { "GlobalIllumination",   "SpecularReflection",   true  },
        { "GlobalIllumination",   "LightingComposite",    true  },
        { "GIDenoiser",           "LightingComposite",    false },
        { "SpecularReflection",   "LightingComposite",    false },
        { "LightingComposite",    "SkyAndCloud",          false },
        { "SkyAndCloud",          "Translucency",         false },
        { "ParticleSimulation",   "ParticleAndBillboard", false },
        { "Translucency",         "ParticleAndBillboard", false },
        { "ParticleAndBillboard", "TemporalAA",           false },
        { "TemporalAA",           "AccumulationDoF",      false },
        { "AccumulationDoF",      "EyeAdaptation",        false },
        { "AccumulationDoF",      "SPDBloom",             false },
        { "AccumulationDoF",      "PostProcess",          false },
        { "EyeAdaptation",        "PostProcess",          false },
        { "SPDBloom",             "PostProcess",          false }
    };
    static const FStageEdge GRayTracingEdges[] = {
        { "SkeletalSkinning",       "GPUSceneUpdate",         false },
        { "GPUSceneUpdate",         "RayTracingCore",         false },
        { "DynamicWind",            "RayTracingCore",         true  },
        { "DeferredDecal",          "RayTracingCore",         true  },
        { "RayTracingCore",         "RayTracingAccumulation", false },
        { "RayTracingAccumulation", "RayTracingDenoiser",     false },
        { "RayTracingCore",         "RayTracingDenoiser",     true  },
        { "RayTracingDenoiser",     "SkyAndCloud",            false },
        { "SkyAndCloud",            "Translucency",           false },
        { "ParticleSimulation",     "ParticleAndBillboard",   false },
        { "Translucency",           "ParticleAndBillboard",   false },
        { "ParticleAndBillboard",   "AccumulationDoF",        false },
        { "AccumulationDoF",        "EyeAdaptation",          false },
        { "AccumulationDoF",        "SPDBloom",               false },
        { "AccumulationDoF",        "PostProcess",            false },
        { "EyeAdaptation",          "PostProcess",            false },
        { "SPDBloom",               "PostProcess",            false }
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

        const bool bFromNull = !FromP || FromP->GetDesc().bIsNullImplementation;
        const bool bToNull   = !ToP || ToP->GetDesc().bIsNullImplementation;
        const ImU32 SrcTint = EditorUI::UiStageColorMuted(Edge.FromStage, (bFromNull || bToNull) ? 85 : 215);
        const ImU32 LineCol = Edge.bDashed
            ? EditorUI::UiStageColorMuted(Edge.FromStage, (bFromNull || bToNull) ? 65 : 155)
            : SrcTint;

        DrawCurvedWireWithArrow(DL, P0, P3, LineCol, Edge.bDashed ? 1.6f : 2.1f, Edge.bDashed, Scale);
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

        // Soft drop shadow + obsidian card body + gem-tone header matching References 1/2/3
        const float Rad = 7.0f * Scale;
        const float HeaderH = 26.0f * Scale;
        const ImU32 AccentCol = StageHeaderColor(Slot.StageId, bIsNull);
        DL->AddRectFilled(ImVec2(N0.x + 2.0f, N0.y + 4.0f), ImVec2(N1.x + 2.0f, N1.y + 4.0f), IM_COL32(0, 0, 0, 95), Rad);
        const ImU32 BodyCol = bIsNull ? EditorUI::UiHexCol32(0x131720, 175) : EditorUI::UiHexCol32(0x161B24, 248);
        DL->AddRectFilled(N0, N1, BodyCol, Rad);
        DL->AddRectFilled(N0, ImVec2(N1.x, N0.y + HeaderH), AccentCol, Rad, ImDrawFlags_RoundCornersTop);

        const bool bSelected = (Slot.StageId == SelectedStageId);
        if (bIsNull)
        {
            DrawDashedRect(DL, N0, N1,
                bSelected ? EditorUI::UiHexCol32(0xF59E0B) : (bNodeHovered ? EditorUI::UiHexCol32(0x64748B) : EditorUI::UiHexCol32(0x384152, 210)),
                Rad, bSelected ? 2.2f : 1.4f);
        }
        else
        {
            const ImU32 BorderCol = bSelected
                ? EditorUI::UiHexCol32(0x60A5FA)
                : (bNodeHovered ? AccentCol : EditorUI::UiHexCol32(0x2A3244, 240));
            DL->AddRect(N0, N1, BorderCol, Rad, 0, bSelected ? 2.2f : (bNodeHovered ? 1.8f : 1.1f));
        }

        const float FontSize = std::max(11.0f, 13.5f * Scale);
        const ImU32 TitleCol = bIsNull ? EditorUI::UiHexCol32(0x94A3B8) : IM_COL32(255, 255, 255, 255);
        DL->AddText(nullptr, FontSize, ImVec2(N0.x + 9.0f * Scale, N0.y + 5.5f * Scale), TitleCol, Slot.DisplayName.ToString().c_str());

        if (Slot.TierIndex > 0u)
        {
            const bool bAsync = (Slot.PreferredQueue == ERHIQueueType::AsyncCompute);
            char TierBadge[32]{};
            std::snprintf(TierBadge, sizeof(TierBadge), "T%02u·%s", Slot.TierIndex, bAsync ? "Async" : "Gfx");
            const ImVec2 TqSz = ImGui::CalcTextSize(TierBadge);
            const float TqW = TqSz.x * 0.72f + 10.0f * Scale;
            const ImVec2 TqP0(N0.x + 6.0f * Scale, N0.y - 16.0f * Scale);
            const ImVec2 TqP1(TqP0.x + TqW, N0.y - 1.5f * Scale);
            DL->AddRectFilled(TqP0, TqP1,
                bAsync ? EditorUI::UiHexCol32(0x0F766E, 235) : EditorUI::UiHexCol32(0x1E293B, 225), 3.0f * Scale);
            DL->AddText(nullptr, std::max(9.5f, 10.0f * Scale), ImVec2(TqP0.x + 5.0f * Scale, TqP0.y + 1.5f * Scale),
                bAsync ? EditorUI::UiHexCol32(0x99F6E4) : EditorUI::UiHexCol32(0x94A3B8), TierBadge);
        }

        const float GpuMs = Stat ? Stat->GpuTimeMs : 0.0f;
        char TimeBadge[32]{};
        std::snprintf(TimeBadge, sizeof(TimeBadge), "%.2f ms", GpuMs);
        const ImVec2 TbSz = ImGui::CalcTextSize(TimeBadge);
        DL->AddText(nullptr, FontSize * 0.86f, ImVec2(N1.x - TbSz.x * 0.92f - 8.0f * Scale, N0.y + 6.5f * Scale),
            bIsNull ? EditorUI::UiHexCol32(0x64748B) : IM_COL32(255, 255, 255, 235), TimeBadge);

        if (bIsNull)
        {
            const bool bTakenByDLRR = (Slot.StageId == "GIDenoiser") &&
                                      (Graph.GetStageImpl("TemporalAA") == "DLRRDenoiserPass");
            if (bTakenByDLRR)
            {
                DL->AddText(nullptr, FontSize * 0.86f, ImVec2(N0.x + 9.0f * Scale, N0.y + HeaderH + 10.0f * Scale),
                    EditorUI::UiHexCol32(0x38BDF8), "已由 DLRR 统一重建接管");
                DL->AddText(nullptr, FontSize * 0.78f, ImVec2(N0.x + 9.0f * Scale, N0.y + HeaderH + 30.0f * Scale),
                    EditorUI::UiHexCol32(0x94A3B8), "RawGI 直通合成 · 零开销跳过");
            }
            else
            {
                DL->AddText(nullptr, FontSize * 0.86f, ImVec2(N0.x + 9.0f * Scale, N0.y + HeaderH + 10.0f * Scale),
                    EditorUI::UiHexCol32(0x748096), LOCTEXT("RG_DisabledBadge", "空实现 / 已关闭").ToString().c_str());
                DL->AddText(nullptr, FontSize * 0.80f, ImVec2(N0.x + 9.0f * Scale, N0.y + HeaderH + 30.0f * Scale),
                    EditorUI::UiHexCol32(0x525D70), "VRAM: 0 B · 右键启用");
            }
        }
        else
        {
            const auto FP = Pass->GetMemoryFootprint(ViewportSize);
            // Implementation pill badge
            const char* ImplName = Pass->GetDesc().TypeName.c_str();
            const ImVec2 ImplSz = ImGui::CalcTextSize(ImplName);
            const ImVec2 PillP0(N0.x + 8.0f * Scale, N0.y + HeaderH + 6.0f * Scale);
            const ImVec2 PillP1(std::min(N1.x - 8.0f * Scale, PillP0.x + ImplSz.x * 0.82f + 12.0f * Scale), PillP0.y + 17.0f * Scale);
            DL->AddRectFilled(PillP0, PillP1, EditorUI::UiHexCol32(0x0E1219, 235), 4.0f * Scale);
            DL->AddRect(PillP0, PillP1, EditorUI::UiHexCol32(0x283142), 4.0f * Scale, 0, 1.0f);
            DL->AddText(nullptr, FontSize * 0.78f, ImVec2(PillP0.x + 6.0f * Scale, PillP0.y + 2.5f * Scale),
                EditorUI::UiHexCol32(0xCBD5E1), ImplName);

            char VramLine[64]{};
            std::snprintf(VramLine, sizeof(VramLine), "VRAM: %s", FormatBytes(FP.GpuPersistentBytes).c_str());
            DL->AddText(nullptr, FontSize * 0.78f, ImVec2(N0.x + 9.0f * Scale, N0.y + HeaderH + 27.0f * Scale),
                EditorUI::UiHexCol32(0x6EE7B7), VramLine);

            // Input pins (left edge) and Output pins (right edge)
            const auto& Ins  = Pass->GetDesc().Inputs;
            const auto& Outs = Pass->GetDesc().Outputs;
            const size_t InCount  = std::min<size_t>(Ins.size(), 8);
            const size_t OutCount = std::min<size_t>(Outs.size(), 8);
            const size_t PinRows  = std::max(InCount, OutCount);
            if (PinRows > 0)
            {
                const float DivY = N0.y + HeaderH + 44.0f * Scale;
                DL->AddLine(ImVec2(N0.x + 8.0f * Scale, DivY), ImVec2(N1.x - 8.0f * Scale, DivY),
                    EditorUI::UiHexCol32(0x262E3D, 210), 1.0f);
            }

            const float PinFontSz = FontSize * 0.76f;
            const float HalfColMaxW = (NodeW * 0.44f) * Scale;
            ImFont* CurFont = ImGui::GetFont();
            auto DrawPinLabelClipped = [&](const FString& Label, float X, float Y, float MaxW, ImU32 Col, bool bRightAlign)
            {
                const ImVec2 Sz = CurFont->CalcTextSizeA(PinFontSz, FLT_MAX, 0.0f, Label.c_str());
                const float DrawX = bRightAlign ? (X - std::min(Sz.x, MaxW)) : X;
                const ImVec4 Clip(bRightAlign ? (X - MaxW) : X, Y - 2.0f, bRightAlign ? X : (X + MaxW), Y + PinFontSz + 4.0f);
                DL->AddText(CurFont, PinFontSz, ImVec2(DrawX, Y), Col, Label.c_str(), nullptr, 0.0f, &Clip);
            };

            const ImU32 InPinCol = EditorUI::UiHexCol32(0x34D399);
            const ImU32 InHaloCol = EditorUI::UiHexCol32(0x34D399, 85);
            for (size_t i = 0; i < InCount; ++i)
            {
                const auto& Pin = Ins[i];
                const float PinY = N0.y + HeaderH + (54.0f + static_cast<float>(i) * 18.0f) * Scale;
                const ImVec2 PinPos(N0.x, PinY);
                const float PinR = 4.2f * Scale;

                DL->AddCircleFilled(PinPos, PinR + 1.5f, InHaloCol);
                DL->AddCircleFilled(PinPos, PinR, InPinCol);
                DL->AddCircle(PinPos, PinR, EditorUI::UiHexCol32(0x0E1117), 0, 1.2f);
                DrawPinLabelClipped(Pin.Name, N0.x + 9.0f * Scale, PinY - PinFontSz * 0.50f,
                    HalfColMaxW, EditorUI::UiHexCol32(0xA7F3D0, 230), false);
            }

            for (size_t i = 0; i < OutCount; ++i)
            {
                const auto& Pin = Outs[i];
                const float PinY = N0.y + HeaderH + (54.0f + static_cast<float>(i) * 18.0f) * Scale;
                const ImVec2 PinPos(N1.x, PinY);
                const float PinR = 4.4f * Scale;

                DL->AddCircleFilled(PinPos, PinR + 1.5f, EditorUI::UiStageColorMuted(Slot.StageId, 95));
                DL->AddCircleFilled(PinPos, PinR, AccentCol);
                DL->AddCircle(PinPos, PinR, EditorUI::UiHexCol32(0x0E1117), 0, 1.2f);
                DrawPinLabelClipped(Pin.Name, N1.x - 9.0f * Scale, PinY - PinFontSz * 0.50f,
                    HalfColMaxW, EditorUI::UiHexCol32(0xCBD5E1, 240), true);
            }
        }

        const auto StagePreviews = GetStagePreviewOptions(Slot.StageId, Pass);
        bool bStageIsPreviewed = false;
        if (InOutInspect.IsActive())
        {
            for (const auto& Opt : StagePreviews)
            {
                if (InOutInspect.PinName == Opt.PinName) { bStageIsPreviewed = true; break; }
            }
        }
        if (bStageIsPreviewed)
        {
            const ImVec2 TagP0(N0.x + 8.0f * Scale, N0.y - 16.0f * Scale);
            const ImVec2 TagP1(TagP0.x + 54.0f * Scale, N0.y - 1.0f * Scale);
            DL->AddRectFilled(TagP0, TagP1, EditorUI::UiHexCol32(0x0E7490, 240), 3.0f * Scale);
            DL->AddText(nullptr, std::max(10.0f, 10.5f * Scale), ImVec2(TagP0.x + 8.0f * Scale, TagP0.y + 1.5f * Scale),
                IM_COL32(255, 255, 255, 255), "预览中");
        }

        // Interaction: right-click switches impl, Ctrl+right-click switches output preview, left-drag moves node, Ctrl+hover tooltip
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
                bStageFocusDetailsRequested = false; // Do NOT steal focus from context/preview popup!
                if (IO.KeyCtrl)
                {
                    PreviewMenuStageId = Slot.StageId;
                    ImGui::OpenPopup("##StagePreviewMenu");
                }
                else
                {
                    ContextMenuStageId = Slot.StageId;
                    ImGui::OpenPopup("##StageContextMenu");
                }
            }
            if (!IO.KeyAlt && ImGui::IsMouseClicked(ImGuiMouseButton_Left) && DraggingStageId.empty())
            {
                SelectedStageId = Slot.StageId;
                bStageJustClicked = true;
                bStageFocusDetailsRequested = true;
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

    // Subtle bottom-left category legend matching Reference 3
    if (CanvasSize.x > 460.0f && CanvasSize.y > 180.0f)
    {
        struct FLegendItem { const char* Name; uint32 Hex; bool bHollow; };
        static const FLegendItem GLegend[] = {
            { "可见性", 0x2563EB, false }, { "阴影/光照", 0xEA580C, false },
            { "全局光照", 0x16A34A, false }, { "特效/云/透明", 0x7C3AED, false },
            { "后处理", 0x475569, false }, { "空实现", 0x475569, true }
        };
        const float LY = CanvasP1.y - 24.0f;
        float LX = CanvasP0.x + 14.0f;
        float TotalW = 16.0f;
        for (const auto& L : GLegend) TotalW += ImGui::CalcTextSize(L.Name).x * 0.85f + 26.0f;
        DL->AddRectFilled(ImVec2(CanvasP0.x + 8.0f, LY - 4.0f), ImVec2(CanvasP0.x + TotalW, CanvasP1.y - 6.0f), EditorUI::UiHexCol32(0x0E1117, 232), 5.0f);
        DL->AddRect(ImVec2(CanvasP0.x + 8.0f, LY - 4.0f), ImVec2(CanvasP0.x + TotalW, CanvasP1.y - 6.0f), EditorUI::UiHexCol32(0x262D3D, 220), 5.0f, 0, 1.0f);
        for (const auto& L : GLegend)
        {
            const ImVec2 DotP(LX + 5.0f, LY + 7.0f);
            if (L.bHollow) DL->AddCircle(DotP, 3.8f, EditorUI::UiHexCol32(L.Hex), 12, 1.2f);
            else DL->AddCircleFilled(DotP, 3.8f, EditorUI::UiHexCol32(L.Hex));
            DL->AddText(nullptr, 12.0f, ImVec2(LX + 13.0f, LY), EditorUI::UiHexCol32(0x94A3B8), L.Name);
            LX += ImGui::CalcTextSize(L.Name).x * 0.85f + 26.0f;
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
                    const FString Hint = Pipeline.ApplyStageImplWithCoupling(Slot->StageId, ImplName);
                    StatusToast = "已切换: " + Slot->DisplayName.ToString() + " -> " + ImplName;
                    if (!Hint.empty()) StatusToast += " | " + Hint;
                    StatusToastTimer = Hint.empty() ? 2.5f : 4.0f;
                }
            }

            if (Slot->bAllowNullImplementation)
            {
                if (!Slot->AvailablePassTypeNames.empty()) ImGui::Separator();
                const bool bSelected = (CurrentImpl == "NullRenderPass");
                if (ImGui::MenuItem(LOCTEXT("Stage_NullPass", "空实现 (关闭 / 零开销直通)").ToString().c_str(), nullptr, bSelected))
                {
                    const FString Hint = Pipeline.ApplyStageImplWithCoupling(Slot->StageId, "NullRenderPass");
                    StatusToast = "已关闭阶段: " + Slot->DisplayName.ToString();
                    if (!Hint.empty()) StatusToast += " | " + Hint;
                    StatusToastTimer = Hint.empty() ? 2.5f : 4.0f;
                }
            }
        }
        ImGui::EndPopup();
    }

    // Ctrl+Right-click popup to switch intermediate output preview for this stage
    if (ImGui::BeginPopup("##StagePreviewMenu"))
    {
        const FRenderStageSlot* Slot = FRenderStageRegistry::Get().FindStageSlot(PreviewMenuStageId);
        if (Slot)
        {
            const FRenderPass* P = Pipeline.GetActivePass(Slot->StageId);
            const bool bIsNull = !P || P->GetDesc().bIsNullImplementation;
            const auto Opts = GetStagePreviewOptions(Slot->StageId, P);
            const auto PublishedPins = Pipeline.GetPublishedPinNames();

            ImGui::TextDisabled("%s — 切换输出预览", Slot->DisplayName.ToString().c_str());
            ImGui::Separator();
            if (ImGui::MenuItem("最终输出 (正常渲染)", nullptr, !InOutInspect.IsActive()))
            {
                InOutInspect.Clear();
                StatusToast = "已恢复最终输出画面";
                StatusToastTimer = 2.0f;
            }
            if (bIsNull)
            {
                ImGui::Separator();
                ImGui::MenuItem("(当前阶段已关闭，无可用输出)", nullptr, false, false);
            }
            else if (Opts.empty())
            {
                ImGui::Separator();
                ImGui::MenuItem("(最终输出阶段)", nullptr, false, false);
            }
            else
            {
                ImGui::Separator();
                for (const auto& Opt : Opts)
                {
                    const bool bAvailable = PublishedPins.empty() ||
                        std::find(PublishedPins.begin(), PublishedPins.end(), Opt.PinName) != PublishedPins.end();
                    const bool bSel = InOutInspect.IsActive() && InOutInspect.PinName == Opt.PinName;
                    const FString ItemLabel = bAvailable ? FString(Opt.Label) : (FString(Opt.Label) + " [未生成]");
                    if (ImGui::MenuItem(ItemLabel.c_str(), nullptr, bSel, bAvailable))
                    {
                        InOutInspect.PinName = Opt.PinName;
                        InOutInspect.Mode = Opt.Mode;
                        InOutInspect.DisplayLabel = Opt.Label;
                        StatusToast = FString("输出预览: ") + Opt.Label;
                        StatusToastTimer = 2.0f;
                    }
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

    // Draw curved dependency edges with arrowheads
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
            const ImU32 LineCol = (Node.bCulled || Snap.Passes[Dep].bCulled)
                ? IM_COL32(105, 112, 122, 100)
                : IM_COL32(115, 200, 175, 190);
            DrawCurvedWireWithArrow(DL, P0, P3, LineCol, 1.8f, Node.bCulled || Snap.Passes[Dep].bCulled, Scale);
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

        const ImU32 BodyCol = Node.bCulled ? EditorUI::UiHexCol32(0x131720, 175) : EditorUI::UiHexCol32(0x161B24, 246);
        const ImU32 HeaderCol = Node.bCulled ? EditorUI::UiHexCol32(0x2A303E, 195) : EditorUI::UiHexCol32(0x0891B2, 255);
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
