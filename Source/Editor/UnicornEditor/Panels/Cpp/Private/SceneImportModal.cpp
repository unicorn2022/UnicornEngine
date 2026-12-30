#include "EditorPanelsInternal.h"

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
