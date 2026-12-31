#include "EngineEscMenu.h"
#include "UIOverlayPass.h"
#include "Engine.h"
#include "RenderPipeline.h"
#include "World.h"
#include "DLSSContext.h"
#include "GPUScene.h"

#include <SDL.h>
#include <imgui.h>

#include <algorithm>
#include <cmath>
#include <cstdio>

namespace
{
    ImVec4 SrgbToLinearColor(float R, float G, float B, float A, bool bSRGB)
    {
        if (!bSRGB) return ImVec4(R, G, B, A);
        auto C = [](float V) {
            return (V <= 0.04045f) ? (V / 12.92f) : std::pow((V + 0.055f) / 1.055f, 2.4f);
        };
        return ImVec4(C(R), C(G), C(B), A);
    }

    ImU32 SrgbToLinearCol32(int R, int G, int B, int A, bool bSRGB)
    {
        const ImVec4 C = SrgbToLinearColor(R / 255.0f, G / 255.0f, B / 255.0f, A / 255.0f, bSRGB);
        return IM_COL32(
            std::clamp(static_cast<int>(std::round(C.x * 255.0f)), 0, 255),
            std::clamp(static_cast<int>(std::round(C.y * 255.0f)), 0, 255),
            std::clamp(static_cast<int>(std::round(C.z * 255.0f)), 0, 255),
            std::clamp(static_cast<int>(std::round(C.w * 255.0f)), 0, 255));
    }

    void FormatCountCompact(uint64 N, char* Buf, size_t BufSz)
    {
        if (N >= 1000000ull) std::snprintf(Buf, BufSz, "%.2fM", static_cast<double>(N) / 1e6);
        else if (N >= 1000ull) std::snprintf(Buf, BufSz, "%.1fK", static_cast<double>(N) / 1e3);
        else std::snprintf(Buf, BufSz, "%llu", static_cast<unsigned long long>(N));
    }
}

void FEngineEscMenu::Render(
    FUIOverlayPass& UI,
    FGameModeContext& Ctx,
    const FIntPoint& ViewportSize,
    const FEngineEscMenuOptions& Options)
{
    if (!bOpen) return;

    const bool bSRGB = UI.IsTargetSRGB();
    const float W = static_cast<float>(std::max(1, ViewportSize.X));
    const float H = static_cast<float>(std::max(1, ViewportSize.Y));
    const float Scale = std::clamp(std::max(UI.GetDpiScale(), H / 860.0f), 0.85f, 2.2f);

    // Dim backdrop
    ImGui::GetBackgroundDrawList()->AddRectFilled(
        ImVec2(0.0f, 0.0f),
        ImVec2(W, H),
        SrgbToLinearCol32(6, 8, 14, 185, bSRGB));

    const float ModalW = std::min(W - 36.0f, 880.0f * Scale);
    const float ModalH = std::min(H - 36.0f, 600.0f * Scale);

    ImGui::SetNextWindowPos(ImVec2(W * 0.5f, H * 0.5f), ImGuiCond_Always, ImVec2(0.5f, 0.5f));
    ImGui::SetNextWindowSize(ImVec2(ModalW, ModalH), ImGuiCond_Always);
    ImGui::PushStyleVar(ImGuiStyleVar_WindowRounding, 8.0f * Scale);
    ImGui::PushStyleVar(ImGuiStyleVar_WindowPadding, ImVec2(16.0f * Scale, 14.0f * Scale));
    ImGui::PushStyleColor(ImGuiCol_WindowBg, SrgbToLinearColor(0.07f, 0.09f, 0.13f, 0.96f, bSRGB));
    ImGui::PushStyleColor(ImGuiCol_Border, SrgbToLinearColor(0.32f, 0.42f, 0.58f, 0.85f, bSRGB));

    const ImGuiWindowFlags WinFlags =
        ImGuiWindowFlags_NoTitleBar | ImGuiWindowFlags_NoResize | ImGuiWindowFlags_NoCollapse | ImGuiWindowFlags_NoMove;

    if (ImGui::Begin("##UnicornEngineEscMenu", nullptr, WinFlags))
    {
        // Header bar
        const ImVec4 AccentGold = SrgbToLinearColor(0.95f, 0.78f, 0.40f, 1.0f, bSRGB);
        const ImVec4 AccentCyan = SrgbToLinearColor(0.34f, 0.78f, 0.98f, 1.0f, bSRGB);
        ImFont* TitleFont = static_cast<ImFont*>(UI.GetTitleFont());
        if (TitleFont) ImGui::PushFont(TitleFont);
        ImGui::TextColored(AccentGold, "%s  ·  系统菜单 (ESC)", Options.AppTitle.c_str());
        if (TitleFont) ImGui::PopFont();

        const float Fps = Ctx.Engine ? Ctx.Engine->GetSmoothedFps() : 0.0f;
        const float GpuMs = Ctx.RHI ? Ctx.RHI->GetLastFrameGpuTotalMs() : 0.0f;
        char QuickBuf[128]{};
        std::snprintf(QuickBuf, sizeof(QuickBuf), "%dx%d  |  %.0f FPS  |  GPU %.2f ms",
            ViewportSize.X, ViewportSize.Y, Fps, GpuMs);
        ImGui::TextDisabled("%s", QuickBuf);
        ImGui::Separator();
        ImGui::Spacing();

        // Two-column layout: Left 4-category list + Right detail pane
        const float NavW = 185.0f * Scale;
        const float ContentH = ImGui::GetContentRegionAvail().y;

        ImGui::BeginChild("##EscNavList", ImVec2(NavW, ContentH), true);
        struct FNavItem { EEscMenuCategory Cat; const char* Label; const char* Sub; };
        const FNavItem Items[4] = {
            { EEscMenuCategory::RenderSettings, "渲染配置", "管线 / 超分 / GI" },
            { EEscMenuCategory::GameSettings,   "游戏配置", "场景 / 序列 / 控制" },
            { EEscMenuCategory::Resources,      "当前资源", "显存 / 耗时 / 资产" },
            { EEscMenuCategory::Exit,           "退出游戏", "继续 / 菜单 / 退出" }
        };
        for (int i = 0; i < 4; ++i)
        {
            const bool bSelected = (Category == Items[i].Cat);
            ImGui::PushStyleColor(ImGuiCol_Button,
                bSelected ? SrgbToLinearColor(0.16f, 0.36f, 0.54f, 0.96f, bSRGB)
                          : SrgbToLinearColor(0.10f, 0.13f, 0.19f, 0.78f, bSRGB));
            ImGui::PushStyleColor(ImGuiCol_ButtonHovered,
                SrgbToLinearColor(0.20f, 0.42f, 0.62f, 0.96f, bSRGB));
            ImGui::PushStyleColor(ImGuiCol_Border,
                bSelected ? AccentCyan : SrgbToLinearColor(0.24f, 0.30f, 0.40f, 0.55f, bSRGB));
            ImGui::PushStyleVar(ImGuiStyleVar_FrameRounding, 5.0f * Scale);
            ImGui::PushStyleVar(ImGuiStyleVar_FrameBorderSize, bSelected ? 1.5f : 1.0f);

            const FString BtnLabel = FString(Items[i].Label) + "##Nav_" + std::to_string(i);
            if (ImGui::Button(BtnLabel.c_str(), ImVec2(-1.0f, 52.0f * Scale)))
            {
                Category = Items[i].Cat;
            }
            if (ImGui::IsItemHovered())
            {
                ImGui::SetTooltip("%s", Items[i].Sub);
            }
            ImGui::PopStyleVar(2);
            ImGui::PopStyleColor(3);
            ImGui::Spacing();
        }
        ImGui::EndChild();

        ImGui::SameLine();

        ImGui::BeginChild("##EscDetailPane", ImVec2(0.0f, ContentH), true);
        switch (Category)
        {
        case EEscMenuCategory::RenderSettings:
            DrawRenderSettingsTab(Ctx, Options);
            break;
        case EEscMenuCategory::GameSettings:
            DrawGameSettingsTab(Ctx, Options);
            break;
        case EEscMenuCategory::Resources:
            DrawResourcesTab(Ctx, ViewportSize);
            break;
        case EEscMenuCategory::Exit:
            DrawExitTab(Ctx, Options, Scale);
            break;
        }
        ImGui::EndChild();
    }
    ImGui::End();

    ImGui::PopStyleColor(2);
    ImGui::PopStyleVar(2);
}

void FEngineEscMenu::DrawRenderSettingsTab(FGameModeContext& Ctx, const FEngineEscMenuOptions& Options)
{
    ImGui::TextColored(ImVec4(0.95f, 0.78f, 0.40f, 1.0f), "渲染配置");
    ImGui::Separator();

    FRenderPipeline* Pipeline = Ctx.Pipeline;
    UWorld* World = Ctx.World;
    if (!Pipeline)
    {
        ImGui::TextDisabled("当前未绑定渲染管线。");
        return;
    }

    auto& Graph = Pipeline->GetGraphAsset();
    const bool bIsRT = (Graph.GetPipelineMode() == ERenderPipelineMode::RayTracing);

    ImGui::TextUnformatted("顶层渲染管线模式");
    if (ImGui::RadioButton("光栅化管线 (Rasterization)", !bIsRT))
        Graph.SetPipelineMode(ERenderPipelineMode::Rasterization);
    ImGui::SameLine();
    if (ImGui::RadioButton("纯光追管线 (PathTracing)", bIsRT))
        Graph.SetPipelineMode(ERenderPipelineMode::RayTracing);
    ImGui::Spacing();

    struct FOpt { const char* Label; const char* Impl; };

    if (!bIsRT)
    {
        const FString VisImpl = Graph.GetStageImpl("Visibility", "GPUDrivenVisibilityPass");
        ImGui::TextUnformatted("可见性阶段 (Visibility)");
        if (ImGui::RadioButton("GPU-Driven (Mesh Shader / Hi-Z)", VisImpl == "GPUDrivenVisibilityPass"))
            Graph.SetStageImpl("Visibility", "GPUDrivenVisibilityPass");
        ImGui::SameLine();
        if (ImGui::RadioButton("Forward Visibility", VisImpl == "ForwardVisibilityPass"))
            Graph.SetStageImpl("Visibility", "ForwardVisibilityPass");

        const FString LightImpl = Graph.GetStageImpl("DeferredLighting", "ClusteredDeferredLightingPass");
        ImGui::TextUnformatted("延迟光照 (DeferredLighting)");
        if (ImGui::RadioButton("Clustered 16×9×24", LightImpl == "ClusteredDeferredLightingPass"))
            Graph.SetStageImpl("DeferredLighting", "ClusteredDeferredLightingPass");
        ImGui::SameLine();
        if (ImGui::RadioButton("Standard Deferred", LightImpl == "StandardDeferredLightingPass"))
            Graph.SetStageImpl("DeferredLighting", "StandardDeferredLightingPass");

        const FString GIImpl = Graph.GetStageImpl("GlobalIllumination", "ReSTIRGIPass");
        ImGui::TextUnformatted("全局光照 (GlobalIllumination)");
        const FOpt GIOpts[] = {
            { "ReSTIR GI", "ReSTIRGIPass" },
            { "Hybrid",    "HybridGIPass" },
            { "DDGI",      "DDGIPass" },
            { "SSGI",      "SSGIPass" },
            { "关闭##GI",  "NullRenderPass" }
        };
        for (int i = 0; i < 5; ++i)
        {
            if (i > 0) ImGui::SameLine();
            if (ImGui::RadioButton(GIOpts[i].Label, GIImpl == GIOpts[i].Impl))
                Graph.SetStageImpl("GlobalIllumination", GIOpts[i].Impl);
        }

        if (GIImpl == "ReSTIRGIPass")
        {
            ImGui::TextUnformatted("GI 追踪分辨率 (ReSTIR GI)");
            struct FGIResOpt { const char* Label; EReSTIRGIResMode Mode; };
            const FGIResOpt ResOpts[] = {
                { "自适应", EReSTIRGIResMode::Auto },
                { "1/2",    EReSTIRGIResMode::Half },
                { "1/3",    EReSTIRGIResMode::Third },
                { "1/4",    EReSTIRGIResMode::Quarter },
                { "全分辨率", EReSTIRGIResMode::Full }
            };
            const EReSTIRGIResMode CurMode = Pipeline->ReSTIRGIPass.ResolutionMode;
            for (int i = 0; i < 5; ++i)
            {
                if (i > 0) ImGui::SameLine();
                if (ImGui::RadioButton(ResOpts[i].Label, CurMode == ResOpts[i].Mode))
                {
                    Pipeline->ReSTIRGIPass.ResolutionMode = ResOpts[i].Mode;
                    Pipeline->ReSTIRGIPass.ResetHistoryResources();
                    Pipeline->SVGFDenoiserPass.ResetHistoryResources();
                    Pipeline->ReLAXDenoiserPass.ResetHistoryResources();
                }
            }
        }

        const FString TAAImpl = Graph.GetStageImpl("TemporalAA", "DLSSPass");
        const FString DenImpl = Graph.GetStageImpl("GIDenoiser", "SVGFDenoiserPass");
        ImGui::TextUnformatted("GI 降噪器 (GIDenoiser)");
        if (TAAImpl == "DLRRDenoiserPass")
        {
            ImGui::SameLine();
            ImGui::TextColored(ImVec4(0.22f, 0.74f, 0.97f, 1.0f), "(已由 DLSS-RR 统一神经重建接管)");
        }
        const FOpt DenOpts[] = {
            { "SVGF",       "SVGFDenoiserPass" },
            { "ReLAX",      "ReLAXDenoiserPass" },
            { "Bilateral",  "BilateralDenoiserPass" },
            { "关闭##Den",  "NullRenderPass" }
        };
        for (int i = 0; i < 4; ++i)
        {
            if (i > 0) ImGui::SameLine();
            if (ImGui::RadioButton(DenOpts[i].Label, DenImpl == DenOpts[i].Impl))
                Pipeline->ApplyStageImplWithCoupling("GIDenoiser", DenOpts[i].Impl);
        }

        const bool bDLSSAvail = Pipeline->DLSSPass.IsHardwareActive();
        const bool bDLRRAvail = Pipeline->DLRRPass.IsHardwareActive();
        ImGui::TextUnformatted("时域重建与超分 (TemporalAA)");
        if (ImGui::RadioButton("DLSS-SR", TAAImpl == "DLSSPass"))
            Pipeline->ApplyStageImplWithCoupling("TemporalAA", "DLSSPass");
        ImGui::SameLine();
        if (ImGui::RadioButton("DLSS-RR (DLRR)", TAAImpl == "DLRRDenoiserPass"))
            Pipeline->ApplyStageImplWithCoupling("TemporalAA", "DLRRDenoiserPass");
        ImGui::SameLine();
        if (ImGui::RadioButton("TAA", TAAImpl == "TAAPass"))
            Pipeline->ApplyStageImplWithCoupling("TemporalAA", "TAAPass");
        ImGui::SameLine();
        if (ImGui::RadioButton("关闭##TAA", TAAImpl == "NullRenderPass"))
            Pipeline->ApplyStageImplWithCoupling("TemporalAA", "NullRenderPass");
        ImGui::SameLine();
        ImGui::TextDisabled((bDLSSAvail || bDLRRAvail) ? "(NGX 硬件可用)" : "(硬件不支持，自动回退 TAA)");

        if ((TAAImpl == "DLSSPass" && bDLSSAvail) || (TAAImpl == "DLRRDenoiserPass" && bDLRRAvail))
        {
            auto& DLSS = FNvidiaDLSSContext::Get();
            int QIdx = static_cast<int>(DLSS.GetQualityMode());
            const char* QItems[] = { "DLAA (1.00x)", "质量 (0.67x)", "平衡 (0.58x)", "性能 (0.50x)", "超性能 (0.33x)" };
            ImGui::SetNextItemWidth(220.0f);
            const char* Label = (TAAImpl == "DLRRDenoiserPass") ? "DLSS-RR (DLRR) 质量档位" : "DLSS-SR 质量档位";
            if (ImGui::Combo(Label, &QIdx, QItems, 5))
            {
                DLSS.SetQualityMode(static_cast<EDLSSQualityMode>(QIdx));
                DLSS.RequestHistoryReset();
            }
        }
    }
    else
    {
        const FString CoreImpl = Graph.GetStageImpl("RayTracingCore", "ReSTIRPTPass");
        ImGui::TextUnformatted("光追核心 (RayTracingCore)");
        const FOpt CoreOpts[] = {
            { "ReSTIR PT", "ReSTIRPTPass" },
            { "Unbiased PT", "UnbiasedPathTracerPass" },
            { "Direct RT", "DirectRayTracingPass" }
        };
        for (int i = 0; i < 3; ++i)
        {
            if (i > 0) ImGui::SameLine();
            if (ImGui::RadioButton(CoreOpts[i].Label, CoreImpl == CoreOpts[i].Impl))
                Graph.SetStageImpl("RayTracingCore", CoreOpts[i].Impl);
        }

        const FString RtDenImpl = Graph.GetStageImpl("RayTracingDenoiser", "RayTracingSVGFDenoiserPass");
        ImGui::TextUnformatted("光追降噪器 (RayTracingDenoiser)");
        const FOpt RtDenOpts[] = {
            { "DLRR",       "RayTracingDLRRDenoiserPass" },
            { "SVGF",       "RayTracingSVGFDenoiserPass" },
            { "ReBLUR",     "RayTracingReBLURDenoiserPass" },
            { "关闭##RTDen","NullRenderPass" }
        };
        for (int i = 0; i < 4; ++i)
        {
            if (i > 0) ImGui::SameLine();
            if (ImGui::RadioButton(RtDenOpts[i].Label, RtDenImpl == RtDenOpts[i].Impl))
                Graph.SetStageImpl("RayTracingDenoiser", RtDenOpts[i].Impl);
        }

        const FString AccumImpl = Graph.GetStageImpl("RayTracingAccumulation", "ProgressiveAccumulationPass");
        ImGui::TextUnformatted("渐进累积 (RayTracingAccumulation)");
        if (ImGui::RadioButton("开启##PTAcc", AccumImpl == "ProgressiveAccumulationPass"))
            Graph.SetStageImpl("RayTracingAccumulation", "ProgressiveAccumulationPass");
        ImGui::SameLine();
        if (ImGui::RadioButton("关闭##PTAcc", AccumImpl == "NullRenderPass"))
            Graph.SetStageImpl("RayTracingAccumulation", "NullRenderPass");

        if (CoreImpl == "ReSTIRPTPass")
        {
            int SPP = static_cast<int>(Pipeline->ReSTIRPTPass.SamplesPerPixel);
            int Bounces = static_cast<int>(Pipeline->ReSTIRPTPass.MaxBounces);
            if (ImGui::SliderInt("每像素采样数 (SPP)", &SPP, 1, 8))
            {
                Pipeline->ReSTIRPTPass.SamplesPerPixel = static_cast<uint32>(SPP);
                Pipeline->ProgressiveAccumPass.ResetHistoryResources();
            }
            if (ImGui::SliderInt("最大弹射次数", &Bounces, 1, 12))
            {
                Pipeline->ReSTIRPTPass.MaxBounces = static_cast<uint32>(Bounces);
                Pipeline->ProgressiveAccumPass.ResetHistoryResources();
            }
        }
        else if (CoreImpl == "UnbiasedPathTracerPass")
        {
            int SPP = static_cast<int>(Pipeline->UnbiasedPathTracerPass.SamplesPerPixel);
            int Bounces = static_cast<int>(Pipeline->UnbiasedPathTracerPass.MaxBounces);
            if (ImGui::SliderInt("每像素采样数 (SPP)", &SPP, 1, 8))
            {
                Pipeline->UnbiasedPathTracerPass.SamplesPerPixel = static_cast<uint32>(SPP);
                Pipeline->ProgressiveAccumPass.ResetHistoryResources();
            }
            if (ImGui::SliderInt("最大弹射次数", &Bounces, 1, 12))
            {
                Pipeline->UnbiasedPathTracerPass.MaxBounces = static_cast<uint32>(Bounces);
                Pipeline->ProgressiveAccumPass.ResetHistoryResources();
            }
        }
    }

    ImGui::Spacing();
    ImGui::Separator();
    ImGui::Spacing();

    float Exp = Pipeline->GetExposure();
    if (ImGui::SliderFloat("曝光 (Exposure)", &Exp, 0.2f, 4.0f, "%.2f"))
        Pipeline->SetExposure(Exp);

    float GI = Pipeline->GetGIIntensity();
    if (ImGui::SliderFloat("GI 强度", &GI, 0.0f, 3.0f, "%.2f"))
        Pipeline->SetGIIntensity(GI);

    if (World)
    {
        ImGui::Checkbox("动态点光源", &World->bEnablePointLights);
        bool bHasSky = false;
        bool bSkyOn = false;
        for (const auto& N : World->Nodes)
        {
            if (N && N->Type == ESceneNodeType::SkyAtmosphere)
            {
                bHasSky = true;
                if (N->bEnabled) bSkyOn = true;
            }
        }
        if (bHasSky)
        {
            ImGui::SameLine();
            if (ImGui::Checkbox("天空与体积云", &bSkyOn))
            {
                for (auto& N : World->Nodes)
                {
                    if (N && N->Type == ESceneNodeType::SkyAtmosphere) N->bEnabled = bSkyOn;
                }
            }
        }
    }

    if (Options.bShowWindowResolutionControls && Ctx.Window)
    {
        ImGui::Spacing();
        ImGui::Separator();
        ImGui::Spacing();
        const Uint32 Flags = SDL_GetWindowFlags(Ctx.Window);
        const bool bIsFull = (Flags & SDL_WINDOW_FULLSCREEN_DESKTOP) != 0 || (Flags & SDL_WINDOW_FULLSCREEN) != 0;
        if (ImGui::Button(bIsFull ? "切换为窗口化 (F11)" : "切换为全屏 (F11)", ImVec2(210.0f, 0.0f)))
        {
            SDL_SetWindowFullscreen(Ctx.Window, bIsFull ? 0u : SDL_WINDOW_FULLSCREEN_DESKTOP);
        }
        if (!bIsFull)
        {
            ImGui::SameLine();
            if (ImGui::Button("720P")) SDL_SetWindowSize(Ctx.Window, 1280, 720);
            ImGui::SameLine();
            if (ImGui::Button("1080P")) SDL_SetWindowSize(Ctx.Window, 1920, 1080);
            ImGui::SameLine();
            if (ImGui::Button("2K")) SDL_SetWindowSize(Ctx.Window, 2560, 1440);
        }
    }
}

void FEngineEscMenu::DrawGameSettingsTab(FGameModeContext& Ctx, const FEngineEscMenuOptions& Options)
{
    ImGui::TextColored(ImVec4(0.95f, 0.78f, 0.40f, 1.0f), "游戏配置");
    ImGui::Separator();

    bool bAnySection = false;

    if (Options.DrawCustomGameSettings)
    {
        bAnySection = true;
        ImGui::TextColored(ImVec4(0.34f, 0.78f, 0.98f, 1.0f), "游戏专属设置");
        Options.DrawCustomGameSettings();
        ImGui::Spacing();
        ImGui::Separator();
        ImGui::Spacing();
    }

    UWorld* World = Ctx.World;
    if (World && (!World->AnimationSequences.empty() || !World->AnimationSequence.Tracks.empty()))
    {
        bAnySection = true;
        ImGui::TextColored(ImVec4(0.34f, 0.78f, 0.98f, 1.0f), "场景动画序列 / 演出曲目");
        const auto& Seq = World->AnimationSequence;
        const float Dur = std::max(0.01f, Seq.Duration);
        ImGui::Text("当前序列：%s", Seq.Name.empty() ? "未命名序列" : Seq.Name.c_str());
        char TimeBuf[64]{};
        std::snprintf(TimeBuf, sizeof(TimeBuf), "%.1f / %.1f s", Seq.CurrentTime, Seq.Duration);
        ImGui::ProgressBar(std::clamp(Seq.CurrentTime / Dur, 0.0f, 1.0f), ImVec2(-1.0f, ImGui::GetFrameHeight()), TimeBuf);

        if (ImGui::Button(Seq.bPlaying ? "暂停 (Space)" : "播放 (Space)", ImVec2(140.0f, 0.0f)))
        {
            World->AnimationSequence.bPlaying = !World->AnimationSequence.bPlaying;
            if (Ctx.Engine) Ctx.Engine->SyncBgmWithActiveSequence(false);
        }
        ImGui::SameLine();
        if (ImGui::Button("重头播放", ImVec2(110.0f, 0.0f)))
        {
            World->AnimationSequence.CurrentTime = 0.0f;
            World->AnimationSequence.bPlaying = true;
            if (Ctx.Engine) Ctx.Engine->SyncBgmWithActiveSequence(true);
        }

        if (World->AnimationSequences.size() > 1)
        {
            ImGui::Spacing();
            ImGui::TextDisabled("切换曲目 / 动作序列（共 %zu 项，PIE/运行时 F1~F4 也可快速切换前 4 项）:",
                World->AnimationSequences.size());
            const float ListH = std::min(190.0f, static_cast<float>(World->AnimationSequences.size()) * 28.0f + 12.0f);
            if (ImGui::BeginChild("##EscSeqList", ImVec2(0.0f, ListH), true))
            {
                for (int i = 0; i < static_cast<int>(World->AnimationSequences.size()); ++i)
                {
                    const bool bActive = (i == World->ActiveSequenceIndex);
                    const auto& Item = World->AnimationSequences[i];
                    char ItemBuf[160]{};
                    std::snprintf(ItemBuf, sizeof(ItemBuf), "[%d] %s  (%.1fs)", i + 1, Item.Name.c_str(), Item.Duration);
                    if (ImGui::Selectable(ItemBuf, bActive))
                    {
                        World->SetActiveAnimationSequence(i, true);
                        World->AnimationSequence.bPlaying = true;
                        if (Ctx.Engine) Ctx.Engine->SyncBgmWithActiveSequence(true);
                        if (Options.OnSceneTitleDirty) Options.OnSceneTitleDirty();
                    }
                }
            }
            ImGui::EndChild();
        }
        ImGui::Spacing();
        ImGui::Separator();
        ImGui::Spacing();
    }

    // Skeletal character controls (only shown if scene actually contains skeletal meshes)
    if (World)
    {
        bool bHasSkel = false;
        for (const auto& N : World->Nodes)
        {
            if (N && N->Type == ESceneNodeType::SkeletalMesh) { bHasSkel = true; break; }
        }
        if (bHasSkel)
        {
            bAnySection = true;
            ImGui::TextColored(ImVec4(0.34f, 0.78f, 0.98f, 1.0f), "骨骼角色控制");
            for (auto& N : World->Nodes)
            {
                if (!N || N->Type != ESceneNodeType::SkeletalMesh) continue;
                ImGui::PushID(static_cast<int>(N->Id));
                ImGui::Text("角色：%s", N->Name.c_str());

                int ModeIdx = static_cast<int>(N->SkelAnimMode);
                const char* ModeItems[] = { "单片段 (SingleClip)", "序列驱动 (Sequencer)", "状态机 (StateMachine)" };
                ImGui::SetNextItemWidth(220.0f);
                if (ImGui::Combo("驱动模式", &ModeIdx, ModeItems, 3))
                {
                    N->SkelAnimMode = static_cast<ESkeletalAnimMode>(ModeIdx);
                    if (N->SkelAnimMode == ESkeletalAnimMode::StateMachine &&
                        N->SkelStateMachine.States.empty() && N->SkelMesh && N->SkelMesh->HasSkeleton())
                    {
                        N->SkelStateMachine = FAnimStateMachine::CreateDefaultForSkeleton(N->SkelMesh->RenderData.Skeleton);
                    }
                    if (Options.OnSceneTitleDirty) Options.OnSceneTitleDirty();
                }

                if (N->SkelAnimMode == ESkeletalAnimMode::SingleClip &&
                    N->SkelMesh && !N->SkelMesh->RenderData.Skeleton.Clips.empty())
                {
                    const auto& Anims = N->SkelMesh->RenderData.Skeleton.Clips;
                    const int CurClip = std::clamp(static_cast<int>(N->SkelClipIndex), 0, static_cast<int>(Anims.size()) - 1);
                    ImGui::SetNextItemWidth(220.0f);
                    if (ImGui::BeginCombo("动作片段", Anims[CurClip].Name.c_str()))
                    {
                        for (int c = 0; c < static_cast<int>(Anims.size()); ++c)
                        {
                            if (ImGui::Selectable(Anims[c].Name.c_str(), c == CurClip))
                            {
                                N->SkelClipIndex = static_cast<uint32>(c);
                            }
                        }
                        ImGui::EndCombo();
                    }
                }
                else if (N->SkelAnimMode == ESkeletalAnimMode::StateMachine && !N->SkelStateMachine.States.empty())
                {
                    bool bHasSpeedParam = false;
                    for (const auto& P : N->SkelStateMachine.FloatParams)
                    {
                        if (P.Name == "Speed") { bHasSpeedParam = true; break; }
                    }
                    for (int s = 0; s < static_cast<int>(N->SkelStateMachine.States.size()); ++s)
                    {
                        if (s > 0) ImGui::SameLine();
                        const bool bAct = (N->SkelStateMachine.CurrentState == s);
                        if (ImGui::RadioButton(N->SkelStateMachine.States[s].Name.c_str(), bAct))
                        {
                            if (bHasSpeedParam)
                            {
                                static const float Presets[3] = { 0.0f, 120.0f, 300.0f };
                                N->SkelStateMachine.SetFloatParam("Speed", s < 3 ? Presets[s] : 0.0f);
                            }
                            else
                            {
                                N->SkelStateMachine.ForceTransitionTo(s);
                            }
                            if (Options.OnSceneTitleDirty) Options.OnSceneTitleDirty();
                        }
                    }
                }
                ImGui::PopID();
            }
            ImGui::Spacing();
            ImGui::Separator();
            ImGui::Spacing();
        }
    }

    if (!Options.bHideDefaultCameraControls && World)
    {
        bAnySection = true;
        ImGui::TextColored(ImVec4(0.34f, 0.78f, 0.98f, 1.0f), "相机与漫游控制");
        ImGui::SliderFloat("漫游速度 (cm/s)", &World->Camera.MoveSpeed, 50.0f, 2500.0f, "%.0f");
        ImGui::SliderFloat("视场角 FOV (°)", &World->Camera.FovDeg, 35.0f, 100.0f, "%.1f");
        if (ImGui::Button("重置默认视角", ImVec2(150.0f, 0.0f)))
        {
            World->ResetCameraToDefault();
            World->SyncCameraToNode();
        }
        ImGui::TextDisabled("提示：按住鼠标右键 + WASD/QE 漫游，滚轮调节速度，Shift 加速。");
    }

    if (!bAnySection)
    {
        ImGui::TextDisabled("当前场景没有额外的可配置游戏项。");
    }
}

void FEngineEscMenu::DrawResourcesTab(FGameModeContext& Ctx, const FIntPoint& ViewportSize)
{
    ImGui::TextColored(ImVec4(0.95f, 0.78f, 0.40f, 1.0f), "当前资源");
    ImGui::Separator();

    const FDynamicRHI* RHI = Ctx.RHI;
    if (!RHI)
    {
        ImGui::TextDisabled("RHI 未就绪。");
        return;
    }

    const auto& Caps = RHI->GetCapabilities();
    const float Fps = Ctx.Engine ? Ctx.Engine->GetSmoothedFps() : 0.0f;
    const float GpuMs = RHI->GetLastFrameGpuTotalMs();
    const uint32 ActivePasses = Ctx.Engine ? Ctx.Engine->GetLastExecutedPasses() : 0;
    const uint32 CulledPasses = Ctx.Engine ? Ctx.Engine->GetLastCulledPasses() : 0;
    const uint64 ValErr = RHI->GetValidationErrorCount();

    ImGui::TextColored(ImVec4(0.34f, 0.78f, 0.98f, 1.0f), "硬件与帧率概览");
    ImGui::Text("GPU: %s (Vulkan %u.%u)", Caps.DeviceName.c_str(), Caps.ApiVersionMajor, Caps.ApiVersionMinor);
    ImGui::Text("分辨率: %dx%d  |  FPS: %.1f (%.2f ms)  |  GPU 帧跨度: %.2f ms",
        ViewportSize.X, ViewportSize.Y, Fps, (Fps > 0.1f ? 1000.0f / Fps : 0.0f), GpuMs);
    ImGui::Text("活跃 RDG Pass: %u  |  裁剪 Pass: %u  |  Vulkan 验证错误: ", ActivePasses, CulledPasses);
    ImGui::SameLine();
    ImGui::TextColored(ValErr == 0 ? ImVec4(0.35f, 0.92f, 0.55f, 1.0f) : ImVec4(1.0f, 0.35f, 0.35f, 1.0f),
        "%llu", static_cast<unsigned long long>(ValErr));
    ImGui::Spacing();

    // VRAM section
    ImGui::TextColored(ImVec4(0.34f, 0.78f, 0.98f, 1.0f), "显存 (VRAM) 实时分布");
    FRHIMemoryStats Mem{};
    const uint64 PeakTransient = Ctx.Engine ? Ctx.Engine->GetTransientPoolPeakBytes() : 0ull;
    const uint64 AliasedSaved = Ctx.Engine ? Ctx.Engine->GetLastAliasedSavedBytes() : 0ull;
    const uint64 GPUSceneBytes = Ctx.GPUScene ? Ctx.GPUScene->GetGpuPersistentBytes() : 0ull;
    constexpr double ToMB = 1.0 / (1024.0 * 1024.0);
    constexpr double ToGB = 1.0 / (1024.0 * 1024.0 * 1024.0);

    if (RHI->GetMemoryStats(Mem))
    {
        const double UsageGB = static_cast<double>(Mem.DeviceLocalUsageBytes) * ToGB;
        const double TotalGB = std::max(0.01, static_cast<double>(Mem.DeviceLocalTotalBytes) * ToGB);
        const double BudgetGB = static_cast<double>(Mem.DeviceLocalBudgetBytes) * ToGB;
        const float Frac = static_cast<float>(std::clamp(UsageGB / TotalGB, 0.0, 1.0));
        const uint64 ExternalBytes = (Mem.DeviceLocalUsageBytes > Mem.VmaDeviceBlockBytes)
            ? (Mem.DeviceLocalUsageBytes - Mem.VmaDeviceBlockBytes) : 0ull;

        char Overlay[128]{};
        std::snprintf(Overlay, sizeof(Overlay), "进程专用显存: %.2f / %.2f GB (预算 %.2f GB)%s",
            UsageGB, TotalGB, BudgetGB, Mem.bHasMemoryBudgetExt ? "" : " [VMA估算]");
        ImGui::ProgressBar(Frac, ImVec2(-1.0f, ImGui::GetFrameHeight()), Overlay);
        ImGui::Text("VMA 物理块: %.1f MB (对象 %.1f MB)",
            static_cast<double>(Mem.VmaDeviceBlockBytes) * ToMB,
            static_cast<double>(Mem.VmaDeviceAllocBytes) * ToMB);
        ImGui::Text("贴图: %.1f MB  |  缓冲: %.1f MB (含光追 AS: %.1f MB)  |  RDG 别名堆: %.1f MB",
            static_cast<double>(Mem.LiveTextureBytes) * ToMB,
            static_cast<double>(Mem.LiveBufferBytes) * ToMB,
            static_cast<double>(Mem.LiveASBytes) * ToMB,
            static_cast<double>(Mem.LiveAliasedHeapBytes) * ToMB);
        ImGui::Text("驱动 / NGX (DLSS·DLRR) / Swapchain: %.1f MB  |  共享内存: %.1f MB",
            static_cast<double>(ExternalBytes) * ToMB,
            static_cast<double>(Mem.HostVisibleUsageBytes) * ToMB);
        ImGui::Text("GPUScene: %.1f MB  |  RDG 瞬态峰值: %.2f MB  |  别名节省: %.2f MB",
            static_cast<double>(GPUSceneBytes) * ToMB,
            static_cast<double>(PeakTransient) * ToMB,
            static_cast<double>(AliasedSaved) * ToMB);
        ImGui::TextDisabled("注：Windows 任务管理器总计另含桌面合成器 (DWM) 与其他进程。");
    }
    else
    {
        ImGui::Text("RDG 瞬态峰值: %.2f MB  |  别名节省: %.2f MB  |  GPUScene: %.1f MB",
            static_cast<double>(PeakTransient) * ToMB,
            static_cast<double>(AliasedSaved) * ToMB,
            static_cast<double>(GPUSceneBytes) * ToMB);
    }

    ImGui::Spacing();
    ImGui::TextColored(ImVec4(0.34f, 0.78f, 0.98f, 1.0f), "场景与几何资产");
    if (Ctx.World)
    {
        const FString SceneLabel = !Ctx.World->SceneFilePath.empty() ? Ctx.World->SceneFilePath : Ctx.World->LoadedModelPath;
        ImGui::Text("当前场景: %s", SceneLabel.empty() ? "(程序化场景)" : SceneLabel.c_str());
        if (Ctx.Engine)
        {
            const FSceneBgmStatus Bgm = Ctx.Engine->GetSceneBgmStatus();
            if (Bgm.bHasBgm)
            {
                ImGui::Text("当前 BGM: %s  (%s %.1f/%.1f s)",
                    Bgm.TrackName.c_str(), Bgm.bPlaying ? "播放中" : "已暂停", Bgm.CurrentTimeSec, Bgm.DurationSec);
            }
        }
        const FSceneGeometryStats Geom = Ctx.World->Scene.ComputeGeometryStats(nullptr);
        char TriBuf[32], VertBuf[32];
        FormatCountCompact(Geom.TotalTriangles, TriBuf, sizeof(TriBuf));
        FormatCountCompact(Geom.TotalVertices, VertBuf, sizeof(VertBuf));
        ImGui::Text("几何: 三角面 %s  |  顶点 %s  |  点光源 %u",
            TriBuf, VertBuf, static_cast<uint32>(Ctx.World->Scene.PointLights.size()));
    }
    if (Ctx.GPUScene)
    {
        ImGui::Text("GPUScene: 唯一模型 %u  |  实例 %u  |  Meshlet %u  |  自发光三角 %u  |  TLAS: %s",
            Ctx.GPUScene->GetUniqueModelCount(),
            Ctx.GPUScene->GetInstanceCount(),
            Ctx.GPUScene->GetUniqueMeshletCount(),
            Ctx.GPUScene->GetEmissiveTriangleCount(),
            Ctx.GPUScene->HasAccelerationStructure() ? "可用" : "无");
    }

    if (Ctx.Pipeline)
    {
        ImGui::Spacing();
        ImGui::TextColored(ImVec4(0.34f, 0.78f, 0.98f, 1.0f), "各渲染阶段耗时与持久化显存");
        const auto Stats = Ctx.Pipeline->GatherStageStats(*RHI, ViewportSize);
        if (ImGui::BeginTable("##EscStageStats", 4, ImGuiTableFlags_BordersInnerH | ImGuiTableFlags_RowBg | ImGuiTableFlags_Resizable))
        {
            ImGui::TableSetupColumn("阶段", ImGuiTableColumnFlags_WidthStretch, 0.28f);
            ImGui::TableSetupColumn("当前实现", ImGuiTableColumnFlags_WidthStretch, 0.36f);
            ImGui::TableSetupColumn("耗时 (ms)", ImGuiTableColumnFlags_WidthFixed, 80.0f);
            ImGui::TableSetupColumn("持久化显存", ImGuiTableColumnFlags_WidthFixed, 88.0f);
            ImGui::TableHeadersRow();
            for (const auto& S : Stats)
            {
                if (S.bIsNull) continue;
                ImGui::TableNextRow();
                ImGui::TableSetColumnIndex(0); ImGui::TextUnformatted(S.StageId.c_str());
                ImGui::TableSetColumnIndex(1); ImGui::TextDisabled("%s", S.ImplTypeName.c_str());
                ImGui::TableSetColumnIndex(2); ImGui::Text("%.3f", S.GpuTimeMs);
                ImGui::TableSetColumnIndex(3); ImGui::Text("%.2f MB", static_cast<double>(S.Footprint.GpuPersistentBytes) * ToMB);
            }
            ImGui::EndTable();
        }
    }
}

void FEngineEscMenu::DrawExitTab(FGameModeContext& Ctx, const FEngineEscMenuOptions& Options, float Scale)
{
    ImGui::TextColored(ImVec4(0.95f, 0.78f, 0.40f, 1.0f), "退出游戏");
    ImGui::Separator();
    ImGui::Spacing();

    const bool bIsPIE = (Ctx.InitParams && Ctx.InitParams->bPIEMode);
    ImGui::Text("当前运行：%s%s", Options.AppTitle.c_str(), bIsPIE ? "  [PIE 预览]" : "");
    ImGui::TextDisabled("按 ESC 或点击“继续游戏”返回当前画面。");
    ImGui::Spacing();
    ImGui::Spacing();

    const float BtnW = std::min(300.0f * Scale, ImGui::GetContentRegionAvail().x);
    const float BtnH = 42.0f * Scale;

    if (ImGui::Button("继续游戏 (ESC)", ImVec2(BtnW, BtnH)))
    {
        bOpen = false;
        if (Options.OnClose) Options.OnClose();
    }
    ImGui::Spacing();

    if (Options.OnReturnToMainMenu)
    {
        if (ImGui::Button("返回主菜单", ImVec2(BtnW, BtnH)))
        {
            bOpen = false;
            Options.OnReturnToMainMenu();
        }
        ImGui::Spacing();
    }

    ImGui::PushStyleColor(ImGuiCol_Button, ImVec4(0.62f, 0.16f, 0.16f, 0.95f));
    ImGui::PushStyleColor(ImGuiCol_ButtonHovered, ImVec4(0.78f, 0.22f, 0.22f, 1.0f));
    if (ImGui::Button(bIsPIE ? "退出 PIE" : "退出游戏", ImVec2(BtnW, BtnH)))
    {
        if (Options.OnQuit) Options.OnQuit();
        else if (Ctx.Engine) Ctx.Engine->RequestExit();
    }
    ImGui::PopStyleColor(2);
}
