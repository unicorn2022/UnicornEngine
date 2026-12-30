#pragma once

#include "CoreMinimal.h"
#include "UIOverlayPass.h"

union SDL_Event;

// Reusable engine splash screen displaying the UnicornEngine Logo,
// "Powered by Unicorn Engine", and a clickable GitHub homepage link.
class FEngineSplashScreen
{
public:
    static constexpr float DefaultDurationSec = 3.2f;
    static constexpr const char* DefaultGitHubUrl = "https://github.com/unicorn2022";

    void Initialize(FUIOverlayPass& UIOverlay, const FString& InGitHubUrl = DefaultGitHubUrl, float InDurationSec = DefaultDurationSec);
    void Start();
    void Skip();
    bool HandleEvent(const SDL_Event& Ev);
    void Tick(float DeltaSec);
    void Render(FUIOverlayPass& UIOverlay, const FIntPoint& ViewportSize);

    bool IsFinished() const { return bFinished; }
    bool IsActive() const { return bStarted && !bFinished; }
    float GetElapsedSec() const { return ElapsedSec; }
    float GetAlpha() const;
    const FString& GetGitHubUrl() const { return GitHubUrl; }

private:
    FUITextureHandle LogoTexture;
    FString GitHubUrl = DefaultGitHubUrl;
    float DurationSec = DefaultDurationSec;
    float ElapsedSec = 0.0f;
    bool bStarted = false;
    bool bFinished = false;
    bool bSkipping = false;
    float SkipStartAlpha = 1.0f;
    float SkipElapsed = 0.0f;

    // Cached link hit-rect so clicking the GitHub link opens the browser without skipping.
    float LinkMinX = 0.0f, LinkMinY = 0.0f;
    float LinkMaxX = 0.0f, LinkMaxY = 0.0f;
    bool bLinkHovered = false;
};
