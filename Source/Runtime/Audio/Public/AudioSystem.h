#pragma once

#include "CoreMinimal.h"
#include "Math/UnicornMath.h"

struct FSpatialAttenuation
{
    float Gain = 1.0f; // [0, 1]
    float Pan = 0.0f;  // [-1, 1] left..right
};

// Cross-platform multi-channel BGM + pooled SFX + 3D spatial audio system (M29-4 / GAP-04).
// Uses single-header miniaudio when available; gracefully degrades in headless CI without audio devices.
class FAudioSystem
{
public:
    FAudioSystem();
    ~FAudioSystem();

    bool Initialize(bool bHeadlessNoDevice = false);
    void Shutdown();
    bool IsInitialized() const { return bInitialized; }

    void SetMasterVolume(float Volume);
    float GetMasterVolume() const { return MasterVolume; }

    void SetListenerTransform(const FVector& Position, const FVector& Forward, const FVector& Up);

    // Multi-track BGM with smooth cross-fade
    bool PlayBGM(const FString& FilePath, float CrossFadeSec = 1.0f, float TargetVolume = 0.7f);
    void SetBGMVolume(float Volume);
    void StopBGM(float FadeOutSec = 0.4f);

    // Pooled SFX playback (optional 3D world position; MinGain keeps tactical-camera SFX audible)
    bool PlaySFX(const FString& FilePath, float Volume = 1.0f, bool bSpatial3D = false, const FVector& WorldPos = FVector(0.0f, 0.0f, 0.0f), float MaxDistanceCm = 2500.0f, float MinGain = 0.0f);

    void Tick(float DeltaSec);

    // Pure CPU spatial attenuation + stereo panning helper for unit tests & mixer control.
    static FSpatialAttenuation ComputeSpatialAttenuation(
        const FVector& ListenerPos,
        const FVector& ListenerForward,
        const FVector& ListenerUp,
        const FVector& SourcePos,
        float MinDistanceCm = 150.0f,
        float MaxDistanceCm = 2500.0f);

    uint32 GetActiveSfxVoiceCount() const { return ActiveSfxVoices; }
    float GetCurrentBgmFadeBlend() const { return BgmCrossFadeBlend; }

private:
    struct FImpl;
    TUniquePtr<FImpl> Impl;

    bool bInitialized = false;
    bool bHeadless = false;
    float MasterVolume = 1.0f;
    FVector ListenerPos{ 0.0f, 0.0f, 0.0f };
    FVector ListenerForward{ 1.0f, 0.0f, 0.0f };
    FVector ListenerUp{ 0.0f, 0.0f, 1.0f };

    float BgmCrossFadeBlend = 1.0f;
    float BgmCrossFadeDuration = 0.0f;
    float BgmTargetVolume = 0.7f;
    float PrevBgmVolume = 0.0f;
    uint32 ActiveSfxVoices = 0;
};
