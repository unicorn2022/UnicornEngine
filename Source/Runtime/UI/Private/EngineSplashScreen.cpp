#include "EngineSplashScreen.h"
#include "Misc/Paths.h"
#include "Logging/LogMacros.h"

#include <SDL.h>
#include <imgui.h>

#include <algorithm>
#include <cmath>
#include <filesystem>

namespace
{
    float EaseOutCubic(float T)
    {
        T = std::clamp(T, 0.0f, 1.0f);
        const float Inv = 1.0f - T;
        return 1.0f - Inv * Inv * Inv;
    }

    float SmoothStep(float E0, float E1, float X)
    {
        const float T = std::clamp((X - E0) / std::max(1e-4f, E1 - E0), 0.0f, 1.0f);
        return T * T * (3.0f - 2.0f * T);
    }
}

void FEngineSplashScreen::Initialize(FUIOverlayPass& UIOverlay, const FString& InGitHubUrl, float InDurationSec)
{
    GitHubUrl = InGitHubUrl.empty() ? DefaultGitHubUrl : InGitHubUrl;
    DurationSec = std::max(1.5f, InDurationSec);
    ElapsedSec = 0.0f;
    bStarted = true;
    bFinished = false;
    bSkipping = false;
    SkipElapsed = 0.0f;

    const FString BrandDir = FPaths::ContentDir() + "/Engine/Branding/";
    const char* Candidates[] = { "UnicornLogo.png", "UnicornAppIcon.png" };
    for (const char* Name : Candidates)
    {
        const FString FullPath = BrandDir + Name;
        if (std::filesystem::exists(FullPath))
        {
            LogoTexture = UIOverlay.LoadTextureFromFile(FullPath, /*bSRGB=*/true);
            if (LogoTexture.IsValid())
            {
                UNICORN_LOG(LogTemp, Display, "开机动画已加载 Logo: %s (%ux%u)",
                    FullPath.c_str(), LogoTexture.Width, LogoTexture.Height);
                break;
            }
        }
    }
}

void FEngineSplashScreen::Start()
{
    ElapsedSec = 0.0f;
    bStarted = true;
    bFinished = false;
    bSkipping = false;
    SkipElapsed = 0.0f;
}

void FEngineSplashScreen::Skip()
{
    if (bFinished || bSkipping) return;
    bSkipping = true;
    SkipStartAlpha = GetAlpha();
    SkipElapsed = 0.0f;
}

float FEngineSplashScreen::GetAlpha() const
{
    if (bFinished) return 0.0f;
    if (bSkipping)
    {
        return SkipStartAlpha * (1.0f - SmoothStep(0.0f, 0.30f, SkipElapsed));
    }
    const float FadeIn = SmoothStep(0.0f, 0.65f, ElapsedSec);
    const float FadeOut = 1.0f - SmoothStep(DurationSec - 0.75f, DurationSec, ElapsedSec);
    return std::clamp(FadeIn * FadeOut, 0.0f, 1.0f);
}

bool FEngineSplashScreen::HandleEvent(const SDL_Event& Ev)
{
    if (!IsActive()) return false;

    if (Ev.type == SDL_MOUSEBUTTONDOWN && Ev.button.button == SDL_BUTTON_LEFT)
    {
        const float Mx = static_cast<float>(Ev.button.x);
        const float My = static_cast<float>(Ev.button.y);
        if (Mx >= LinkMinX && Mx <= LinkMaxX && My >= LinkMinY && My <= LinkMaxY)
        {
            SDL_OpenURL(GitHubUrl.c_str());
            return true;
        }
        Skip();
        return true;
    }
    if (Ev.type == SDL_KEYDOWN && Ev.key.repeat == 0)
    {
        Skip();
        return true;
    }
    return false;
}

void FEngineSplashScreen::Tick(float DeltaSec)
{
    if (!IsActive()) return;
    if (bSkipping)
    {
        SkipElapsed += DeltaSec;
        if (SkipElapsed >= 0.30f)
        {
            bFinished = true;
        }
        return;
    }
    ElapsedSec += DeltaSec;
    if (ElapsedSec >= DurationSec)
    {
        bFinished = true;
    }
}

void FEngineSplashScreen::Render(FUIOverlayPass& UIOverlay, const FIntPoint& ViewportSize)
{
    if (!IsActive()) return;

    const float W = static_cast<float>(std::max(1, ViewportSize.X));
    const float H = static_cast<float>(std::max(1, ViewportSize.Y));
    const float Scale = UIOverlay.GetDpiScale();
    const float BgAlpha = GetAlpha();
    const float ContentFade = bSkipping ? BgAlpha : SmoothStep(0.10f, 0.75f, ElapsedSec) * (1.0f - SmoothStep(DurationSec - 0.65f, DurationSec, ElapsedSec));
    const float ScaleAnim = 0.88f + 0.12f * EaseOutCubic(ElapsedSec / 0.85f);
    const float Pulse = 0.5f + 0.5f * std::sin(ElapsedSec * 3.1f);
    const float Progress01 = std::clamp(ElapsedSec / DurationSec, 0.0f, 1.0f);

    ImDrawList* DL = ImGui::GetForegroundDrawList();
    // Deep obsidian-navy gradient backdrop
    const ImU32 BgTop = IM_COL32(2, 4, 10, static_cast<int>(255.0f * std::min(1.0f, BgAlpha * 1.15f)));
    const ImU32 BgBot = IM_COL32(6, 10, 22, static_cast<int>(255.0f * std::min(1.0f, BgAlpha * 1.15f)));
    DL->AddRectFilledMultiColor(ImVec2(0, 0), ImVec2(W, H), BgTop, BgTop, BgBot, BgBot);

    const ImVec2 Center(W * 0.5f, H * 0.43f);

    // Subtle radial cyan-gold halo rings breathing behind the logo
    for (int i = 0; i < 4; ++i)
    {
        const float BaseR = (108.0f + i * 38.0f) * Scale * (0.97f + 0.05f * Pulse);
        const int A = static_cast<int>((46 - i * 10) * ContentFade * (0.75f + 0.25f * Pulse));
        const ImU32 Col = (i % 2 == 0) ? IM_COL32(56, 189, 248, A) : IM_COL32(235, 182, 74, A);
        DL->AddCircle(Center, BaseR, Col, 64, 2.0f * Scale);
    }

    // Logo image
    const float LogoMaxDim = 190.0f * Scale * ScaleAnim;
    float LogoW = LogoMaxDim;
    float LogoH = LogoMaxDim;
    if (LogoTexture.IsValid())
    {
        const float Aspect = static_cast<float>(LogoTexture.Width) / static_cast<float>(std::max(1u, LogoTexture.Height));
        if (Aspect >= 1.0f) { LogoH = LogoW / Aspect; }
        else                { LogoW = LogoH * Aspect; }
        const ImVec2 TL(Center.x - LogoW * 0.5f, Center.y - LogoH * 0.5f);
        const ImVec2 BR(Center.x + LogoW * 0.5f, Center.y + LogoH * 0.5f);
        DL->AddImage(
            reinterpret_cast<ImTextureID>(LogoTexture.ImGuiTexId),
            TL, BR, ImVec2(0, 0), ImVec2(1, 1),
            IM_COL32(255, 255, 255, static_cast<int>(255.0f * ContentFade)));
    }

    // Typography: Powered by Unicorn Engine
    ImFont* TitleFont = static_cast<ImFont*>(UIOverlay.GetTitleFont());
    ImFont* BodyFont  = static_cast<ImFont*>(UIOverlay.GetBodyFont());
    ImFont* SmallFont = static_cast<ImFont*>(UIOverlay.GetSmallFont());
    const float TitleSize = (TitleFont ? TitleFont->FontSize : 30.0f * Scale);
    const float BodySize  = (BodyFont  ? BodyFont->FontSize  : 17.0f * Scale);
    const float SmallSize = (SmallFont ? SmallFont->FontSize : 14.0f * Scale);

    const char* MainTitle = "Powered by Unicorn Engine";
    const ImVec2 TSize = TitleFont
        ? TitleFont->CalcTextSizeA(TitleSize, FLT_MAX, 0.0f, MainTitle)
        : ImGui::CalcTextSize(MainTitle);
    const float TitleY = Center.y + LogoH * 0.5f + 28.0f * Scale;
    DL->AddText(TitleFont, TitleSize,
        ImVec2(Center.x - TSize.x * 0.5f, TitleY),
        IM_COL32(246, 206, 108, static_cast<int>(255.0f * ContentFade)),
        MainTitle);

    const char* SubTitle = "C++20  ·  Vulkan 1.3+  ·  Real-Time Ray-Traced Rendering";
    const ImVec2 SSize = SmallFont
        ? SmallFont->CalcTextSizeA(SmallSize, FLT_MAX, 0.0f, SubTitle)
        : ImGui::CalcTextSize(SubTitle);
    const float SubY = TitleY + TSize.y + 10.0f * Scale;
    DL->AddText(SmallFont, SmallSize,
        ImVec2(Center.x - SSize.x * 0.5f, SubY),
        IM_COL32(165, 198, 224, static_cast<int>(230.0f * ContentFade)),
        SubTitle);

    // Clickable GitHub Homepage Link
    const ImVec2 LSize = BodyFont
        ? BodyFont->CalcTextSizeA(BodySize, FLT_MAX, 0.0f, GitHubUrl.c_str())
        : ImGui::CalcTextSize(GitHubUrl.c_str());
    const float LinkX = Center.x - LSize.x * 0.5f;
    const float LinkY = SubY + SSize.y + 18.0f * Scale;
    LinkMinX = LinkX - 10.0f * Scale;
    LinkMinY = LinkY - 4.0f * Scale;
    LinkMaxX = LinkX + LSize.x + 10.0f * Scale;
    LinkMaxY = LinkY + LSize.y + 6.0f * Scale;

    const ImVec2 Mouse = ImGui::GetIO().MousePos;
    bLinkHovered = (Mouse.x >= LinkMinX && Mouse.x <= LinkMaxX && Mouse.y >= LinkMinY && Mouse.y <= LinkMaxY);
    if (bLinkHovered)
    {
        ImGui::SetMouseCursor(ImGuiMouseCursor_Hand);
        DL->AddRectFilled(ImVec2(LinkMinX, LinkMinY), ImVec2(LinkMaxX, LinkMaxY),
            IM_COL32(56, 189, 248, static_cast<int>(42.0f * ContentFade)), 6.0f * Scale);
    }
    const ImU32 LinkCol = bLinkHovered
        ? IM_COL32(130, 224, 255, static_cast<int>(255.0f * ContentFade))
        : IM_COL32(72, 194, 246, static_cast<int>(240.0f * ContentFade));
    DL->AddText(BodyFont, BodySize, ImVec2(LinkX, LinkY), LinkCol, GitHubUrl.c_str());
    DL->AddLine(
        ImVec2(LinkX, LinkY + LSize.y + 2.0f * Scale),
        ImVec2(LinkX + LSize.x, LinkY + LSize.y + 2.0f * Scale),
        LinkCol, bLinkHovered ? 1.8f * Scale : 1.0f * Scale);

    // Thin progress bar near bottom
    const float BarW = std::min(W * 0.36f, 420.0f * Scale);
    const float BarH = 4.0f * Scale;
    const float BarX = (W - BarW) * 0.5f;
    const float BarY = H - 72.0f * Scale;
    DL->AddRectFilled(ImVec2(BarX, BarY), ImVec2(BarX + BarW, BarY + BarH),
        IM_COL32(45, 58, 82, static_cast<int>(180.0f * ContentFade)), BarH * 0.5f);
    DL->AddRectFilled(ImVec2(BarX, BarY), ImVec2(BarX + BarW * Progress01, BarY + BarH),
        IM_COL32(72, 200, 245, static_cast<int>(245.0f * ContentFade)), BarH * 0.5f);

    const char* SkipTip = "点击空白处或按任意键跳过";
    const ImVec2 SkipSz = SmallFont
        ? SmallFont->CalcTextSizeA(SmallSize, FLT_MAX, 0.0f, SkipTip)
        : ImGui::CalcTextSize(SkipTip);
    DL->AddText(SmallFont, SmallSize,
        ImVec2((W - SkipSz.x) * 0.5f, BarY + 14.0f * Scale),
        IM_COL32(148, 163, 184, static_cast<int>(190.0f * ContentFade)),
        SkipTip);
}
