#include "EditorPanelsInternal.h"

// ============================================================================
// SDetailsPanel (Context-Sensitive Inspector: Scene Node OR Render Stage)
// ============================================================================
namespace
{
    void DrawRenderStageInspectorBody(
        UWorld& World,
        FRenderPipeline& Pipeline,
        const FGPUScene& GPUScene,
        FString& InOutSelectedStageId,
        FPinInspectSelection& InOutInspect)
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
        ImGui::TextColored(EditorUI::GetEditorUiPalette().TextMuted, "渲染管线模式");
        const bool bRaster = (ActiveMode == ERenderPipelineMode::Rasterization);
        const float HalfPipeW = std::max(60.0f, (ImGui::GetContentRegionAvail().x - ImGui::GetStyle().ItemSpacing.x) * 0.5f);
        if (EditorUI::SegmentButton("光栅化管线", bRaster, HalfPipeW, EditorUI::UiHexCol32(0x2563EB)))
        {
            if (!bRaster)
            {
                Graph.SetPipelineMode(ERenderPipelineMode::Rasterization);
                Pipeline.ResetHistoryResources();
                InOutInspect.Clear();
                ActiveMode = ERenderPipelineMode::Rasterization;
                InOutSelectedStageId = "Visibility";
            }
        }
        ImGui::SameLine();
        if (EditorUI::SegmentButton("纯光追管线", !bRaster, HalfPipeW, EditorUI::UiHexCol32(0xEA580C)))
        {
            if (bRaster)
            {
                Graph.SetPipelineMode(ERenderPipelineMode::RayTracing);
                Pipeline.ResetHistoryResources();
                InOutInspect.Clear();
                ActiveMode = ERenderPipelineMode::RayTracing;
                InOutSelectedStageId = "RayTracingCore";
            }
        }
        if (ActiveMode == ERenderPipelineMode::RayTracing)
        {
            ImGui::TextDisabled("纯光追独立模式（零光栅化，用于 Ground Truth 参考）。");
        }

        // 0.1 Intermediate Buffer / Output Preview Selector (migrated from Render Graph Editor)
        struct FPreviewOption
        {
            const char* Label;
            const char* PinName;
            EPinInspectMode Mode;
        };
        static const FPreviewOption GRasterPreviews[] = {
            { "GBuffer: 基础色 (Albedo)",                "Albedo",             EPinInspectMode::Albedo },
            { "GBuffer: 金属度 (Metallic)",              "Metallic",           EPinInspectMode::Metallic },
            { "GBuffer: 世界法线 (WorldNormal)",         "WorldNormal",        EPinInspectMode::WorldNormal },
            { "GBuffer: 粗糙度 (Roughness)",             "Roughness",          EPinInspectMode::Roughness },
            { "GBuffer: 自发光 (Emissive)",              "Emissive",           EPinInspectMode::HDRACES },
            { "GBuffer: 环境遮蔽 (AO)",                  "AmbientOcclusion",   EPinInspectMode::AmbientOcclusion },
            { "场景深度 (SceneDepth)",                   "SceneDepth",         EPinInspectMode::SceneDepth },
            { "运动向量 (MotionVector)",                 "MotionVector",       EPinInspectMode::MotionVector },
            { "Hi-Z 深度金字塔 (HiZPyramid)",            "HiZPyramid",         EPinInspectMode::HiZPyramid },
            { "级联阴影图集 (ShadowAtlas)",              "ShadowAtlas",        EPinInspectMode::ShadowAtlas },
            { "直接光照 HDR (SceneColorHDR)",            "SceneColorHDR",      EPinInspectMode::HDRACES },
            { "全局光照辐照度 (GIIrradiance)",           "GIIrradiance",       EPinInspectMode::HDRACES },
            { "SSGI / ReSTIR 降噪输出 (SSGIIrradiance)", "SSGIIrradiance",     EPinInspectMode::HDRACES },
            { "DDGI 辐照度 (DDGIIrradiance)",            "DDGIIrradiance",     EPinInspectMode::HDRACES },
            { "DDGI 探针图集 (DDGIAtlas)",               "DDGIAtlas",          EPinInspectMode::HDRACES },
            { "光照合成 HDR (CompositeHDR)",             "CompositeHDR",       EPinInspectMode::HDRACES },
            { "大气与体积云 HDR (SkyAndCloudHDR)",       "SkyAndCloudHDR",     EPinInspectMode::HDRACES },
            { "半透明合成 HDR (TranslucentHDR)",         "TranslucentHDR",     EPinInspectMode::HDRACES },
            { "粒子与公告牌 HDR (ParticleHDR)",          "ParticleHDR",        EPinInspectMode::HDRACES },
            { "TAA / 超分输出 HDR (TemporalAAHDR)",      "TemporalAAHDR",      EPinInspectMode::HDRACES }
        };
        static const FPreviewOption GRayTracingPreviews[] = {
            { "单帧光追输出 (PathTracingHDR)",           "PathTracingHDR",     EPinInspectMode::HDRACES },
            { "渐进累积输出 (AccumulatedHDR)",           "AccumulatedHDR",     EPinInspectMode::HDRACES },
            { "光追降噪输出 (DenoisedHDR)",              "DenoisedHDR",        EPinInspectMode::HDRACES },
            { "光追引导: 基础色 (PTGuideAlbedo)",        "PTGuideAlbedo",      EPinInspectMode::Albedo },
            { "光追引导: 世界法线 (PTGuideNormalDepth)", "PTGuideNormalDepth", EPinInspectMode::WorldNormal },
            { "光追运动向量 (PTMotionVector)",           "PTMotionVector",     EPinInspectMode::MotionVector },
            { "场景深度 (SceneDepth)",                   "SceneDepth",         EPinInspectMode::SceneDepth },
            { "大气与体积云 HDR (SkyAndCloudHDR)",       "SkyAndCloudHDR",     EPinInspectMode::HDRACES },
            { "半透明合成 HDR (TranslucentHDR)",         "TranslucentHDR",     EPinInspectMode::HDRACES },
            { "粒子与公告牌 HDR (ParticleHDR)",          "ParticleHDR",        EPinInspectMode::HDRACES }
        };

        const FPreviewOption* PreviewOpts = (ActiveMode == ERenderPipelineMode::RayTracing) ? GRayTracingPreviews : GRasterPreviews;
        const size_t PreviewCount = (ActiveMode == ERenderPipelineMode::RayTracing)
            ? (sizeof(GRayTracingPreviews) / sizeof(GRayTracingPreviews[0]))
            : (sizeof(GRasterPreviews) / sizeof(GRasterPreviews[0]));

        const FString FinalOutLabel = LOCTEXT("Details_FinalOutput", "最终输出 (正常渲染)").ToString();
        const FString PreviewComboLabel = LOCTEXT("Details_OutputPreview", "输出预览").ToString();
        FString CurrentPreviewLabel = FinalOutLabel;
        if (InOutInspect.IsActive())
        {
            CurrentPreviewLabel = InOutInspect.DisplayLabel.empty() ? InOutInspect.PinName : InOutInspect.DisplayLabel;
            for (size_t i = 0; i < PreviewCount; ++i)
            {
                if (InOutInspect.PinName == PreviewOpts[i].PinName)
                {
                    CurrentPreviewLabel = PreviewOpts[i].Label;
                    break;
                }
            }
        }

        const TArray<FString> PublishedPins = Pipeline.GetPublishedPinNames();
        ImGui::Spacing();
        if (ImGui::BeginCombo(PreviewComboLabel.c_str(), CurrentPreviewLabel.c_str()))
        {
            const bool bFinalSel = !InOutInspect.IsActive();
            if (ImGui::Selectable(FinalOutLabel.c_str(), bFinalSel))
            {
                InOutInspect.Clear();
            }
            if (bFinalSel) ImGui::SetItemDefaultFocus();
            ImGui::Separator();

            for (size_t i = 0; i < PreviewCount; ++i)
            {
                const auto& Opt = PreviewOpts[i];
                const bool bAvailable = PublishedPins.empty() ||
                    std::find(PublishedPins.begin(), PublishedPins.end(), Opt.PinName) != PublishedPins.end();
                const bool bSel = InOutInspect.IsActive() && InOutInspect.PinName == Opt.PinName;
                const FString ItemLabel = bAvailable ? FString(Opt.Label) : (FString(Opt.Label) + " [未生成]");
                if (ImGui::Selectable(ItemLabel.c_str(), bSel, bAvailable ? 0 : ImGuiSelectableFlags_Disabled))
                {
                    InOutInspect.PinName = Opt.PinName;
                    InOutInspect.Mode = Opt.Mode;
                    InOutInspect.DisplayLabel = Opt.Label;
                }
                if (bSel) ImGui::SetItemDefaultFocus();
            }
            ImGui::EndCombo();
        }
        if (InOutInspect.IsActive())
        {
            if (ImGui::SmallButton(LOCTEXT("Toolbar_ClearInspect", "恢复最终画面").ToString().c_str()))
            {
                InOutInspect.Clear();
            }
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

        // 1. Read-only current stage header (selection is driven by clicking a node in the RenderGraph editor)
        const FString CurrentImpl = Graph.GetStageImpl(ActiveSlot->StageId, "NullRenderPass");
        const FRenderPass* ActivePass = Pipeline.GetPassByTypeName(ActiveSlot->StageId, CurrentImpl);
        {
            const float Scale = EditorUI::GetEditorUiScale();
            const ImU32 AccentCol = EditorUI::UiStageColor(ActiveSlot->StageId, CurrentImpl == "NullRenderPass");
            ImVec2 CardP0 = ImGui::GetCursorScreenPos();
            const float CardW = ImGui::GetContentRegionAvail().x;
            const float CardH = 42.0f * Scale;
            ImDrawList* DL = ImGui::GetWindowDrawList();
            DL->AddRectFilled(CardP0, ImVec2(CardP0.x + CardW, CardP0.y + CardH), EditorUI::UiHexCol32(0x131722, 235), 5.0f * Scale);
            DL->AddRect(CardP0, ImVec2(CardP0.x + CardW, CardP0.y + CardH), EditorUI::UiHexCol32(0x283142, 240), 5.0f * Scale, 0, 1.0f);
            DL->AddRectFilled(CardP0, ImVec2(CardP0.x + 3.5f * Scale, CardP0.y + CardH), AccentCol, 2.0f * Scale, ImDrawFlags_RoundCornersLeft);
            DL->AddCircleFilled(ImVec2(CardP0.x + 15.0f * Scale, CardP0.y + 14.0f * Scale), 3.8f * Scale, AccentCol);
            const FString StageTitle = ActiveSlot->DisplayName.ToString() + " (" + ActiveSlot->StageId + ")";
            DL->AddText(nullptr, ImGui::GetFontSize() * 0.96f, ImVec2(CardP0.x + 25.0f * Scale, CardP0.y + 6.0f * Scale),
                EditorUI::UiHexCol32(0xF1F5F9), StageTitle.c_str());
            DL->AddText(nullptr, ImGui::GetFontSize() * 0.80f, ImVec2(CardP0.x + 25.0f * Scale, CardP0.y + 24.0f * Scale),
                EditorUI::UiHexCol32(0x7C889C), "点击特效图中的阶段节点以切换当前阶段");
            ImGui::Dummy(ImVec2(CardW, CardH + 4.0f * Scale));
        }

        // 2. Active implementation switcher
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

            const auto& Desc = ActivePass->GetDesc();
            if (!Desc.bIsNullImplementation && (!Desc.Inputs.empty() || !Desc.Outputs.empty()))
            {
                ImGui::Spacing();
                if (!Desc.Inputs.empty())
                {
                    ImGui::TextColored(EditorUI::UiHexRGBA(0x34D399), "输入端口:");
                    for (const auto& P : Desc.Inputs)
                    {
                        ImGui::BulletText("%s (%s)", P.DisplayName.ToString().c_str(), P.Name.c_str());
                    }
                }
                if (!Desc.Outputs.empty())
                {
                    ImGui::TextColored(EditorUI::UiHexRGBA(0x60A5FA), "输出端口:");
                    for (const auto& P : Desc.Outputs)
                    {
                        ImGui::BulletText("%s (%s)", P.DisplayName.ToString().c_str(), P.Name.c_str());
                    }
                }
            }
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
            if (CurrentImpl == "ReSTIRPTPass")
            {
                auto& RPT = Pipeline.ReSTIRPTPass;
                ImGui::TextColored(ImVec4(0.45f, 0.88f, 0.98f, 1.0f), "算法: ReSTIR PT (时空路径重采样)");
                ImGui::TextDisabled("GRIS Reconnection Shift + Pairwise MIS");
                int32 Spp = static_cast<int32>(RPT.SamplesPerPixel);
                if (ImGui::SliderInt("每像素采样数 (SPP)", &Spp, 1, 8))
                {
                    RPT.SamplesPerPixel = static_cast<uint32>(Spp);
                    Pipeline.ProgressiveAccumPass.ResetHistoryResources();
                    Pipeline.RayTracingSVGFDenoiserPass.ResetHistoryResources();
                }
                int32 Bounces = static_cast<int32>(RPT.MaxBounces);
                if (ImGui::SliderInt("最大弹射次数", &Bounces, 1, 16))
                {
                    RPT.MaxBounces = static_cast<uint32>(Bounces);
                    Pipeline.ProgressiveAccumPass.ResetHistoryResources();
                    Pipeline.RayTracingSVGFDenoiserPass.ResetHistoryResources();
                }
                if (ImGui::Checkbox("启用时域复用 (Temporal)", &RPT.bEnableTemporalReuse))
                {
                    RPT.ResetHistoryResources();
                    Pipeline.ProgressiveAccumPass.ResetHistoryResources();
                    Pipeline.RayTracingSVGFDenoiserPass.ResetHistoryResources();
                }
                if (RPT.bEnableTemporalReuse)
                {
                    int32 MaxM = static_cast<int32>(RPT.MaxTemporalM);
                    if (ImGui::SliderInt("最大时域置信 M", &MaxM, 1, 64))
                    {
                        RPT.MaxTemporalM = static_cast<uint32>(MaxM);
                    }
                }
                if (ImGui::Checkbox("启用空间复用 (Spatial)", &RPT.bEnableSpatialReuse))
                {
                    Pipeline.ProgressiveAccumPass.ResetHistoryResources();
                    Pipeline.RayTracingSVGFDenoiserPass.ResetHistoryResources();
                }
                if (RPT.bEnableSpatialReuse)
                {
                    int32 K = static_cast<int32>(RPT.SpatialNeighbors);
                    if (ImGui::SliderInt("空间邻居数 (K)", &K, 1, 8))
                    {
                        RPT.SpatialNeighbors = static_cast<uint32>(K);
                    }
                    int32 Rad = static_cast<int32>(RPT.SpatialRadiusPx);
                    if (ImGui::SliderInt("空间搜索半径 (px)", &Rad, 4, 48))
                    {
                        RPT.SpatialRadiusPx = static_cast<uint32>(Rad);
                    }
                }
                if (ImGui::Checkbox("启用自发光 NEE + MIS", &RPT.bEnableEmissiveNEE))
                {
                    RPT.ResetHistoryResources();
                    Pipeline.ProgressiveAccumPass.ResetHistoryResources();
                    Pipeline.RayTracingSVGFDenoiserPass.ResetHistoryResources();
                }
                if (ImGui::Checkbox("启用物理天空环境光", &RPT.bEnableSky))
                {
                    RPT.ResetHistoryResources();
                    Pipeline.ProgressiveAccumPass.ResetHistoryResources();
                    Pipeline.RayTracingSVGFDenoiserPass.ResetHistoryResources();
                    Pipeline.RayTracingReBLURDenoiserPass.ResetHistoryResources();
                }
                if (ImGui::Checkbox("启用主表面替换 (PSR)", &RPT.bEnablePSR))
                {
                    RPT.ResetHistoryResources();
                    Pipeline.ProgressiveAccumPass.ResetHistoryResources();
                    Pipeline.RayTracingSVGFDenoiserPass.ResetHistoryResources();
                    Pipeline.RayTracingReBLURDenoiserPass.ResetHistoryResources();
                }
                if (RPT.bEnablePSR)
                {
                    if (ImGui::SliderFloat("PSR 粗糙度阈值", &RPT.PSRRoughnessThreshold, 0.01f, 0.35f, "%.2f"))
                    {
                        RPT.ResetHistoryResources();
                        Pipeline.ProgressiveAccumPass.ResetHistoryResources();
                        Pipeline.RayTracingSVGFDenoiserPass.ResetHistoryResources();
                        Pipeline.RayTracingReBLURDenoiserPass.ResetHistoryResources();
                    }
                }
                if (ImGui::Button("重置 ReSTIR PT 历史"))
                {
                    RPT.ResetHistoryResources();
                    Pipeline.ProgressiveAccumPass.ResetHistoryResources();
                    Pipeline.RayTracingSVGFDenoiserPass.ResetHistoryResources();
                    Pipeline.RayTracingReBLURDenoiserPass.ResetHistoryResources();
                }
                ImGui::TextDisabled("硬件光追 (RayQuery): %s", RPT.IsHardwareRayQueryAvailable() ? "可用" : "不可用");
            }
            else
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
                if (CurrentImpl == "UnbiasedPathTracerPass")
                {
                    if (ImGui::Checkbox("启用主表面替换 (PSR)", &Pipeline.UnbiasedPathTracerPass.bEnablePSR))
                    {
                        Pipeline.ProgressiveAccumPass.ResetHistoryResources();
                        Pipeline.RayTracingSVGFDenoiserPass.ResetHistoryResources();
                        Pipeline.RayTracingReBLURDenoiserPass.ResetHistoryResources();
                    }
                    if (Pipeline.UnbiasedPathTracerPass.bEnablePSR)
                    {
                        if (ImGui::SliderFloat("PSR 粗糙度阈值", &Pipeline.UnbiasedPathTracerPass.PSRRoughnessThreshold, 0.01f, 0.35f, "%.2f"))
                        {
                            Pipeline.ProgressiveAccumPass.ResetHistoryResources();
                            Pipeline.RayTracingSVGFDenoiserPass.ResetHistoryResources();
                            Pipeline.RayTracingReBLURDenoiserPass.ResetHistoryResources();
                        }
                    }
                }
                ImGui::TextDisabled("硬件光追 (RayQuery): %s", Pipeline.UnbiasedPathTracerPass.IsHardwareRayQueryAvailable() ? "可用" : "不可用");
            }
        }
        else if (StageId == "RayTracingAccumulation")
        {
            const uint32 AccumF = Pipeline.ProgressiveAccumPass.GetAccumulatedFrames();
            const uint32 ActiveSPP = (Pipeline.GetGraphAsset().GetStageImpl("RayTracingCore") == "ReSTIRPTPass")
                ? Pipeline.ReSTIRPTPass.SamplesPerPixel
                : Pipeline.UnbiasedPathTracerPass.SamplesPerPixel;
            const uint32 TotalSamples = AccumF * ActiveSPP;
            ImGui::Text("已累积帧数: %u (总样本: %u SPP)", AccumF, TotalSamples);
            int32 MaxF = static_cast<int32>(Pipeline.ProgressiveAccumPass.MaxAccumFrames);
            if (ImGui::InputInt("最大累积帧 (0=无限)", &MaxF))
            {
                Pipeline.ProgressiveAccumPass.MaxAccumFrames = static_cast<uint32>(std::max(0, MaxF));
            }
            if (ImGui::Button("重置累积缓冲"))
            {
                Pipeline.ProgressiveAccumPass.ResetHistoryResources();
                Pipeline.RayTracingSVGFDenoiserPass.ResetHistoryResources();
                Pipeline.RayTracingReBLURDenoiserPass.ResetHistoryResources();
            }
        }
        else if (StageId == "RayTracingDenoiser")
        {
            if (CurrentImpl == "RayTracingReBLURDenoiserPass")
            {
                auto& RB = Pipeline.RayTracingReBLURDenoiserPass;
                ImGui::TextColored(ImVec4(0.45f, 0.88f, 0.98f, 1.0f), "算法: ReBLUR (NRD 算法原生 HLSL 四阶段)");
                ImGui::TextDisabled("YCoCg+HitDist PrePass / Fast-Slow Anti-Lag / HistoryFix / Poisson");
                int32 MaxAcc = static_cast<int32>(RB.MaxAccumFrames);
                if (ImGui::SliderInt("慢速历史上限 (Frames)", &MaxAcc, 4, 63))
                {
                    RB.MaxAccumFrames = static_cast<uint32>(MaxAcc);
                }
                int32 MaxFast = static_cast<int32>(RB.MaxFastAccumFrames);
                if (ImGui::SliderInt("快速历史上限 (Anti-Lag)", &MaxFast, 1, 16))
                {
                    RB.MaxFastAccumFrames = static_cast<uint32>(std::min(MaxFast, MaxAcc));
                }
                int32 FixF = static_cast<int32>(RB.HistoryFixFrames);
                if (ImGui::SliderInt("HistoryFix 帧数", &FixF, 0, 8))
                {
                    RB.HistoryFixFrames = static_cast<uint32>(FixF);
                }
                ImGui::SliderFloat("最大模糊半径 (px)", &RB.MaxBlurRadius, 2.0f, 36.0f, "%.1f");
                ImGui::SliderFloat("Anti-Lag 灵敏度", &RB.AntiLagStrength, 0.0f, 1.0f, "%.2f");
                ImGui::SliderFloat("HitDistance 缩放", &RB.HitDistScale, 0.5f, 12.0f, "%.1f");
                ImGui::SliderFloat("平面距离敏感度", &RB.PlaneDistSensitivity, 0.005f, 0.15f, "%.3f");
                ImGui::Checkbox("启用 PrePass 预滤波", &RB.bEnablePrePass);
                ImGui::Checkbox("启用 HistoryFix 反遮挡修复", &RB.bEnableHistoryFix);
                if (ImGui::Checkbox("动态模式启用时域累积", &RB.bEnableTemporal))
                {
                    RB.ResetHistoryResources();
                }
                if (ImGui::Checkbox("启用反照率/自发光解调 (含 PSR)", &RB.bDemodulateAlbedo))
                {
                    RB.ResetHistoryResources();
                }
                if (ImGui::Button("重置 ReBLUR 历史"))
                {
                    RB.ResetHistoryResources();
                }
            }
            else
            {
                auto& DN = Pipeline.RayTracingSVGFDenoiserPass;
                ImGui::TextColored(ImVec4(0.45f, 0.88f, 0.98f, 1.0f), "算法: 全分辨率 SVGF (AOV 解调 + 方差小波)");
                ImGui::TextDisabled("静态累积使用 Var/N 无偏收敛; 动态模式使用 MV 时域重投影");
                int32 Iters = static_cast<int32>(DN.AtrousIterations);
                if (ImGui::SliderInt("À-Trous 迭代次数", &Iters, 0, 5))
                {
                    DN.AtrousIterations = static_cast<uint32>(Iters);
                }
                ImGui::SliderFloat("亮度边缘容差 (PhiColor)", &DN.PhiColor, 0.25f, 16.0f, "%.2f");
                ImGui::SliderFloat("法线边缘锐度 (PhiNormal)", &DN.PhiNormal, 8.0f, 512.0f, "%.0f");
                ImGui::SliderFloat("深度梯度容差 (PhiDepth)", &DN.PhiDepth, 0.25f, 16.0f, "%.2f");
                if (ImGui::Checkbox("动态模式启用时域重投影", &DN.bEnableTemporal))
                {
                    DN.ResetHistoryResources();
                }
                if (ImGui::Checkbox("启用反照率/自发光解调", &DN.bDemodulateAlbedo))
                {
                    DN.ResetHistoryResources();
                }
                ImGui::Checkbox("启用 6σ 萤火虫柔抑制 (动态模式)", &DN.bFireflySuppression);
                if (ImGui::Button("重置降噪历史"))
                {
                    DN.ResetHistoryResources();
                }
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
    FPinInspectSelection& InOutInspect,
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
    if (EditorUI::SegmentButton("场景节点", bNodeMode, HalfBtnW, EditorUI::UiHexCol32(0x2563EB)))
    {
        InOutMode = EInspectorMode::SceneNode;
    }
    ImGui::SameLine();
    if (EditorUI::SegmentButton("渲染阶段", !bNodeMode, HalfBtnW, EditorUI::UiHexCol32(0x2563EB)))
    {
        InOutMode = EInspectorMode::RenderStage;
    }
    ImGui::Separator();

    ImGui::PushItemWidth(std::max(80.0f, ImGui::GetContentRegionAvail().x * 0.56f));

    if (InOutMode == EInspectorMode::RenderStage)
    {
        DrawRenderStageInspectorBody(World, Pipeline, GPUScene, InOutSelectedStageId, InOutInspect);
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
        if (EditorUI::SectionHeader(LOCTEXT("Details_Transform", "变换").ToString().c_str(), true))
        {
            float Pos[3] = { Node->Transform.Position.X, Node->Transform.Position.Y, Node->Transform.Position.Z };
            if (EditorUI::DragFloat3Axis("位置 (cm)", Pos, 2.5f, 0.0f, 0.0f, "%.1f"))
            {
                Node->Transform.Position = FVector(Pos[0], Pos[1], Pos[2]);
            }
            float Rot[3] = { Node->Transform.Rotation.Pitch, Node->Transform.Rotation.Yaw, Node->Transform.Rotation.Roll };
            if (EditorUI::DragFloat3Axis("旋转 (°)", Rot, 0.5f, -180.0f, 180.0f, "%.1f"))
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
                if (EditorUI::DragFloat3Axis("缩放", Scl, 0.02f, 0.01f, 100.0f, "%.2f"))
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
            int StyleIdx = static_cast<int>(Node->ParticleStyle);
            const char* PartStyleItems[] = { "深渊浮烬 (AmbientEmbers)", "旋涡上升 (VortexSwirl)", "喷泉迸射 (RadialFountain)", "轨道星环 (OrbitalHalo)", "飘落星尘 (FallingStardust)" };
            if (ImGui::Combo("发射模式", &StyleIdx, PartStyleItems, 5))
            {
                Node->ParticleStyle = static_cast<EParticleEmitterStyle>(StyleIdx);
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

