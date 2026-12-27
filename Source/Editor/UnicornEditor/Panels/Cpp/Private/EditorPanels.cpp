#include "EditorPanels.h"
#include "Localization/LocalizationManager.h"

#include <imgui.h>
#include <cstdio>

FViewportPanelResult SViewportPanel::Draw(
    void* ImGuiViewportTexId,
    const FIntPoint& CurrentRTSize,
    float Fps,
    const FRenderPipeline& Pipeline,
    FPinInspectSelection& InOutInspect)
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

        // Subtle overlay badge (FPS, resolution, active pipeline, pin inspection clear button)
        ImDrawList* DL = ImGui::GetWindowDrawList();
        char Overlay[256]{};
        std::snprintf(Overlay, sizeof(Overlay), "FPS: %.1f | %dx%d | %s + %s",
            Fps, CurrentRTSize.X, CurrentRTSize.Y,
            Pipeline.GetGraphAsset().GetStageImpl("Visibility").c_str(),
            Pipeline.GetGraphAsset().GetStageImpl("DeferredLighting").c_str());
        const ImVec2 TextSize = ImGui::CalcTextSize(Overlay);
        DL->AddRectFilled(
            ImVec2(ImgPos.x + 8.0f, ImgPos.y + 8.0f),
            ImVec2(ImgPos.x + 20.0f + TextSize.x, ImgPos.y + 14.0f + TextSize.y),
            IM_COL32(16, 18, 24, 185), 4.0f);
        DL->AddText(ImVec2(ImgPos.x + 14.0f, ImgPos.y + 11.0f), IM_COL32(232, 238, 246, 255), Overlay);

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

void SOutlinerPanel::Draw(UWorld& World)
{
    const FString Title = LOCTEXT("Panel_Outliner", "场景大纲").ToString() + "###OutlinerPanel";
    if (!ImGui::Begin(Title.c_str()))
    {
        ImGui::End();
        return;
    }

    ImGui::PushItemWidth(ImGui::GetContentRegionAvail().x * 0.56f);

    if (ImGui::Selectable(LOCTEXT("Details_DirLight", "主方向光 (太阳)").ToString().c_str(), SelectedItemIndex == 0))
        SelectedItemIndex = 0;

    char LightLabel[128]{};
    std::snprintf(LightLabel, sizeof(LightLabel), "%s (%zu)",
        LOCTEXT("Details_PointLights", "动态点光源").ToString().c_str(), World.Scene.PointLights.size());
    if (ImGui::Selectable(LightLabel, SelectedItemIndex == 1))
        SelectedItemIndex = 1;

    ImGui::Separator();
    for (size_t i = 0; i < World.Scene.Primitives.size(); ++i)
    {
        auto& P = World.Scene.Primitives[i];
        if (!P) continue;
        ImGui::PushID(static_cast<int>(i));
        ImGui::Checkbox("##vis", &P->bVisible);
        ImGui::SameLine();
        if (ImGui::Selectable(P->Name.c_str(), SelectedItemIndex == static_cast<int32>(2 + i)))
            SelectedItemIndex = static_cast<int32>(2 + i);
        ImGui::PopID();
    }
    ImGui::End();
}

void SDetailsPanel::Draw(UWorld& World, FRenderPipeline& Pipeline)
{
    const FString Title = LOCTEXT("Panel_Details", "属性检视器").ToString() + "###DetailsPanel";
    if (!ImGui::Begin(Title.c_str()))
    {
        ImGui::End();
        return;
    }

    ImGui::PushItemWidth(ImGui::GetContentRegionAvail().x * 0.56f);

    if (ImGui::CollapsingHeader(LOCTEXT("Details_DirLight", "主方向光 (太阳)").ToString().c_str(), ImGuiTreeNodeFlags_DefaultOpen))
    {
        float Dir[3] = { World.Scene.DirectionalLight.Direction.X, World.Scene.DirectionalLight.Direction.Y, World.Scene.DirectionalLight.Direction.Z };
        if (ImGui::SliderFloat3("方向", Dir, -1.0f, 1.0f))
        {
            const FVector N = FVector(Dir[0], Dir[1], Dir[2]).GetSafeNormal();
            if (N.SizeSquared() > 1e-4f) World.Scene.DirectionalLight.Direction = N;
        }
        float Col[3] = { World.Scene.DirectionalLight.Color.X, World.Scene.DirectionalLight.Color.Y, World.Scene.DirectionalLight.Color.Z };
        if (ImGui::ColorEdit3("颜色", Col))
        {
            World.Scene.DirectionalLight.Color = FVector(Col[0], Col[1], Col[2]);
        }
        ImGui::SliderFloat("强度", &World.Scene.DirectionalLight.Intensity, 0.0f, 15.0f);
    }

    if (ImGui::CollapsingHeader(LOCTEXT("Details_PointLights", "动态点光源").ToString().c_str(), ImGuiTreeNodeFlags_DefaultOpen))
    {
        ImGui::Checkbox("启用点光源", &World.bEnablePointLights);
        ImGui::Checkbox("动态轨道动画", &World.bAnimatePointLights);
        ImGui::SliderFloat("强度倍率", &World.PointLightIntensityScale, 0.0f, 4.0f);
        ImGui::TextDisabled("当前光源数量: %zu", World.Scene.PointLights.size());
    }

    if (ImGui::CollapsingHeader(LOCTEXT("Details_GI", "全局光照 (GI)").ToString().c_str(), ImGuiTreeNodeFlags_DefaultOpen))
    {
        const FString ActiveGI = Pipeline.GetGraphAsset().GetStageImpl("GlobalIllumination", "NullRenderPass");
        ImGui::TextDisabled("当前模式: %s", ActiveGI.c_str());
        ImGui::TextDisabled("DDGI 后端: %s",
            Pipeline.DDGIPass.IsUsingHardwareRayQuery() ? "VK_KHR_ray_query 硬件光追" : "低频 Probe / Sky 降级");
        float GIInt = Pipeline.GetGIIntensity();
        if (ImGui::SliderFloat("GI 强度", &GIInt, 0.0f, 3.0f))
        {
            Pipeline.SetGIIntensity(GIInt);
        }
        ImGui::SliderFloat("SSGI 半径 (cm)", &Pipeline.SSGIPass.RayRadiusCm, 60.0f, 800.0f);
        ImGui::SliderFloat("DDGI 滞后系数", &Pipeline.DDGIPass.Hysteresis, 0.50f, 0.99f);
    }

    if (ImGui::CollapsingHeader(LOCTEXT("Details_PostProcess", "后处理与曝光").ToString().c_str(), ImGuiTreeNodeFlags_DefaultOpen))
    {
        float Exp = Pipeline.GetExposure();
        if (ImGui::SliderFloat("曝光度 (Exposure)", &Exp, 0.2f, 4.0f))
        {
            Pipeline.SetExposure(Exp);
        }
    }

    if (ImGui::CollapsingHeader(LOCTEXT("Details_Camera", "摄像机").ToString().c_str(), ImGuiTreeNodeFlags_DefaultOpen))
    {
        ImGui::TextDisabled("位置: (%.1f, %.1f, %.1f)", World.Camera.Position.X, World.Camera.Position.Y, World.Camera.Position.Z);
        ImGui::TextDisabled("朝向: Yaw %.1f° / Pitch %.1f°", World.Camera.YawDeg, World.Camera.PitchDeg);
        ImGui::SliderFloat("移动速度 (cm/s)", &World.Camera.MoveSpeed, 50.0f, 2000.0f);
        ImGui::SliderFloat("FOV (°)", &World.Camera.FovDeg, 25.0f, 95.0f);
        if (ImGui::Button(LOCTEXT("Details_ResetCam", "重置相机视角").ToString().c_str()))
        {
            World.ResetCameraToDefault();
        }
    }

    ImGui::PopItemWidth();
    ImGui::End();
}

void SProfilerPanel::Draw(
    const TArray<FStageRuntimeStats>& Stats,
    uint32 ActivePasses,
    uint32 CulledPasses,
    uint64 PeakTransientBytes,
    uint64 ValidationErrors)
{
    const FString Title = LOCTEXT("Panel_Profiler", "内存与 GPU 剖析器").ToString() + "###ProfilerPanel";
    if (!ImGui::Begin(Title.c_str()))
    {
        ImGui::End();
        return;
    }

    ImGui::PushItemWidth(ImGui::GetContentRegionAvail().x * 0.56f);

    ImGui::Text("%s: %u   |   %s: %u   |   %s: %.2f MB   |   %s: ",
        LOCTEXT("Profiler_ActivePasses", "活跃 RDG Pass").ToString().c_str(), ActivePasses,
        LOCTEXT("Profiler_CulledPasses", "裁剪 Pass").ToString().c_str(), CulledPasses,
        LOCTEXT("Profiler_PeakTransient", "瞬态显存峰值").ToString().c_str(),
        static_cast<double>(PeakTransientBytes) / (1024.0 * 1024.0),
        LOCTEXT("Profiler_Validation", "Vulkan 验证错误").ToString().c_str());
    ImGui::SameLine();
    ImGui::TextColored(ValidationErrors == 0 ? ImVec4(0.35f, 0.92f, 0.55f, 1.0f) : ImVec4(1.0f, 0.35f, 0.35f, 1.0f),
        "%llu", static_cast<unsigned long long>(ValidationErrors));

    ImGui::Separator();
    if (ImGui::BeginTable("##ProfilerTable", 4, ImGuiTableFlags_Borders | ImGuiTableFlags_RowBg | ImGuiTableFlags_Resizable))
    {
        ImGui::TableSetupColumn(LOCTEXT("Profiler_Stage", "阶段").ToString().c_str());
        ImGui::TableSetupColumn(LOCTEXT("Profiler_Impl", "当前实现").ToString().c_str());
        ImGui::TableSetupColumn(LOCTEXT("Profiler_Time", "GPU 耗时 (ms)").ToString().c_str());
        ImGui::TableSetupColumn(LOCTEXT("Profiler_VRAM", "持久化显存").ToString().c_str());
        ImGui::TableHeadersRow();

        for (const auto& S : Stats)
        {
            ImGui::TableNextRow();
            ImGui::TableSetColumnIndex(0);
            ImGui::TextUnformatted(S.StageId.c_str());
            ImGui::TableSetColumnIndex(1);
            if (S.bIsNull)
                ImGui::TextDisabled("%s", S.ImplTypeName.c_str());
            else
                ImGui::TextUnformatted(S.ImplTypeName.c_str());
            ImGui::TableSetColumnIndex(2);
            ImGui::Text("%.2f", S.GpuTimeMs);
            ImGui::TableSetColumnIndex(3);
            ImGui::Text("%.2f MB", static_cast<double>(S.Footprint.GpuPersistentBytes) / (1024.0 * 1024.0));
        }
        ImGui::EndTable();
    }
    ImGui::End();
}
