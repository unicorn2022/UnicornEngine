#include "AudioSystem.h"
#include "Logging/LogMacros.h"

#include <algorithm>
#include <cmath>
#include <vector>

#if defined(UNICORN_HAS_MINIAUDIO) && UNICORN_HAS_MINIAUDIO
#define MINIAUDIO_IMPLEMENTATION
#include <miniaudio.h>
#endif

#if defined(_WIN32)
#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <windows.h>

namespace
{
    std::wstring Utf8ToWide(const FString& Utf8)
    {
        if (Utf8.empty()) return {};
        const int Len = MultiByteToWideChar(CP_UTF8, 0, Utf8.c_str(), static_cast<int>(Utf8.size()), nullptr, 0);
        if (Len <= 0) return {};
        std::wstring Wide(static_cast<size_t>(Len), L'\0');
        MultiByteToWideChar(CP_UTF8, 0, Utf8.c_str(), static_cast<int>(Utf8.size()), Wide.data(), Len);
        return Wide;
    }
}
#endif

struct FAudioSystem::FImpl
{
#if defined(UNICORN_HAS_MINIAUDIO) && UNICORN_HAS_MINIAUDIO
    ma_engine Engine{};
    bool bEngineInit = false;

    ma_sound BgmSlots[2]{};
    bool bBgmLoaded[2]{ false, false };
    uint32 ActiveBgmSlot = 0;

    static constexpr uint32 MaxSfxVoices = 24;
    struct FSfxVoice
    {
        ma_sound Sound{};
        bool bLoaded = false;
        bool bSpatial = false;
    };
    FSfxVoice SfxPool[MaxSfxVoices]{};
    uint32 NextSfxCursor = 0;
#endif
};

FAudioSystem::FAudioSystem() : Impl(std::make_unique<FImpl>()) {}
FAudioSystem::~FAudioSystem() { Shutdown(); }

bool FAudioSystem::Initialize(bool bHeadlessNoDevice)
{
    if (bInitialized) return true;
    bHeadless = bHeadlessNoDevice;

#if defined(UNICORN_HAS_MINIAUDIO) && UNICORN_HAS_MINIAUDIO
    ma_engine_config Cfg = ma_engine_config_init();
    if (bHeadlessNoDevice)
    {
        Cfg.noDevice = MA_TRUE;
        Cfg.channels = 2;
        Cfg.sampleRate = 48000;
    }
    if (ma_engine_init(&Cfg, &Impl->Engine) == MA_SUCCESS)
    {
        Impl->bEngineInit = true;
        ma_engine_set_volume(&Impl->Engine, MasterVolume);
        bInitialized = true;
        UNICORN_LOG(LogTemp, Display, "FAudioSystem (miniaudio) 初始化完成 | Headless=%s", bHeadlessNoDevice ? "YES" : "NO");
        return true;
    }
    if (!bHeadlessNoDevice)
    {
        // Graceful fallback to no-device mixer on CI / headless VMs without audio hardware
        Cfg = ma_engine_config_init();
        Cfg.noDevice = MA_TRUE;
        Cfg.channels = 2;
        Cfg.sampleRate = 48000;
        if (ma_engine_init(&Cfg, &Impl->Engine) == MA_SUCCESS)
        {
            Impl->bEngineInit = true;
            bHeadless = true;
            bInitialized = true;
            UNICORN_LOG(LogTemp, Warning, "未检测到音频设备，FAudioSystem 已切换为无头混音模式");
            return true;
        }
    }
#endif
    bInitialized = true;
    return true;
}

void FAudioSystem::Shutdown()
{
    if (!bInitialized) return;
#if defined(UNICORN_HAS_MINIAUDIO) && UNICORN_HAS_MINIAUDIO
    if (Impl && Impl->bEngineInit)
    {
        for (uint32 i = 0; i < 2; ++i)
        {
            if (Impl->bBgmLoaded[i])
            {
                ma_sound_uninit(&Impl->BgmSlots[i]);
                Impl->bBgmLoaded[i] = false;
            }
        }
        for (auto& V : Impl->SfxPool)
        {
            if (V.bLoaded)
            {
                ma_sound_uninit(&V.Sound);
                V.bLoaded = false;
            }
        }
        ma_engine_uninit(&Impl->Engine);
        Impl->bEngineInit = false;
    }
#endif
    ActiveSfxVoices = 0;
    bInitialized = false;
}

void FAudioSystem::SetMasterVolume(float Volume)
{
    MasterVolume = std::clamp(Volume, 0.0f, 2.0f);
#if defined(UNICORN_HAS_MINIAUDIO) && UNICORN_HAS_MINIAUDIO
    if (Impl && Impl->bEngineInit)
    {
        ma_engine_set_volume(&Impl->Engine, MasterVolume);
    }
#endif
}

void FAudioSystem::SetListenerTransform(const FVector& Position, const FVector& Forward, const FVector& Up)
{
    ListenerPos = Position;
    ListenerForward = Forward.GetSafeNormal();
    ListenerUp = Up.GetSafeNormal();
#if defined(UNICORN_HAS_MINIAUDIO) && UNICORN_HAS_MINIAUDIO
    if (Impl && Impl->bEngineInit)
    {
        ma_engine_listener_set_position(&Impl->Engine, 0, Position.X * 0.01f, Position.Y * 0.01f, Position.Z * 0.01f);
        ma_engine_listener_set_direction(&Impl->Engine, 0, ListenerForward.X, ListenerForward.Y, ListenerForward.Z);
        ma_engine_listener_set_world_up(&Impl->Engine, 0, ListenerUp.X, ListenerUp.Y, ListenerUp.Z);
    }
#endif
}

bool FAudioSystem::PlayBGM(const FString& FilePath, float CrossFadeSec, float TargetVolume)
{
    if (!bInitialized || FilePath.empty()) return false;
    BgmTargetVolume = std::clamp(TargetVolume, 0.0f, 2.0f);
    BgmCrossFadeDuration = std::max(0.0f, CrossFadeSec);
    BgmCrossFadeBlend = (BgmCrossFadeDuration > 0.001f) ? 0.0f : 1.0f;
#if defined(UNICORN_HAS_MINIAUDIO) && UNICORN_HAS_MINIAUDIO
    if (!Impl || !Impl->bEngineInit) return false;
    const uint32 NextSlot = 1u - Impl->ActiveBgmSlot;
    if (Impl->bBgmLoaded[NextSlot])
    {
        ma_sound_uninit(&Impl->BgmSlots[NextSlot]);
        Impl->bBgmLoaded[NextSlot] = false;
    }
#if defined(_WIN32)
    if (ma_sound_init_from_file_w(&Impl->Engine, Utf8ToWide(FilePath).c_str(), MA_SOUND_FLAG_STREAM, nullptr, nullptr, &Impl->BgmSlots[NextSlot]) != MA_SUCCESS)
#else
    if (ma_sound_init_from_file(&Impl->Engine, FilePath.c_str(), MA_SOUND_FLAG_STREAM, nullptr, nullptr, &Impl->BgmSlots[NextSlot]) != MA_SUCCESS)
#endif
    {
        return false;
    }
    Impl->bBgmLoaded[NextSlot] = true;
    PrevBgmVolume = Impl->bBgmLoaded[Impl->ActiveBgmSlot] ? ma_sound_get_volume(&Impl->BgmSlots[Impl->ActiveBgmSlot]) : 0.0f;
    Impl->ActiveBgmSlot = NextSlot;
    ma_sound_set_looping(&Impl->BgmSlots[NextSlot], MA_TRUE);
    ma_sound_set_spatialization_enabled(&Impl->BgmSlots[NextSlot], MA_FALSE);
    ma_sound_set_volume(&Impl->BgmSlots[NextSlot], BgmTargetVolume * BgmCrossFadeBlend);
    ma_sound_start(&Impl->BgmSlots[NextSlot]);
    return true;
#else
    return false;
#endif
}

void FAudioSystem::SetBGMVolume(float Volume)
{
    BgmTargetVolume = std::clamp(Volume, 0.0f, 2.0f);
#if defined(UNICORN_HAS_MINIAUDIO) && UNICORN_HAS_MINIAUDIO
    if (Impl && Impl->bEngineInit && Impl->bBgmLoaded[Impl->ActiveBgmSlot])
    {
        ma_sound_set_volume(&Impl->BgmSlots[Impl->ActiveBgmSlot], BgmTargetVolume * BgmCrossFadeBlend);
    }
#endif
}

void FAudioSystem::StopBGM(float FadeOutSec)
{
    BgmTargetVolume = 0.0f;
    BgmCrossFadeDuration = std::max(0.0f, FadeOutSec);
    BgmCrossFadeBlend = (BgmCrossFadeDuration > 0.001f) ? 0.0f : 1.0f;
#if defined(UNICORN_HAS_MINIAUDIO) && UNICORN_HAS_MINIAUDIO
    if (Impl && Impl->bEngineInit && FadeOutSec <= 0.001f)
    {
        for (uint32 i = 0; i < 2; ++i)
        {
            if (Impl->bBgmLoaded[i]) ma_sound_stop(&Impl->BgmSlots[i]);
        }
    }
#endif
}

bool FAudioSystem::PlaySFX(const FString& FilePath, float Volume, bool bSpatial3D, const FVector& WorldPos, float MaxDistanceCm, float MinGain)
{
    if (!bInitialized || FilePath.empty()) return false;
#if defined(UNICORN_HAS_MINIAUDIO) && UNICORN_HAS_MINIAUDIO
    if (!Impl || !Impl->bEngineInit) return false;
    const uint32 Idx = Impl->NextSfxCursor++ % FImpl::MaxSfxVoices;
    auto& V = Impl->SfxPool[Idx];
    if (V.bLoaded)
    {
        ma_sound_uninit(&V.Sound);
        V.bLoaded = false;
    }
#if defined(_WIN32)
    if (ma_sound_init_from_file_w(&Impl->Engine, Utf8ToWide(FilePath).c_str(), 0, nullptr, nullptr, &V.Sound) != MA_SUCCESS)
#else
    if (ma_sound_init_from_file(&Impl->Engine, FilePath.c_str(), 0, nullptr, nullptr, &V.Sound) != MA_SUCCESS)
#endif
    {
        return false;
    }
    V.bLoaded = true;
    V.bSpatial = bSpatial3D;
    // Disable miniaudio's built-in inverse-distance curve so we never double-attenuate
    // against ComputeSpatialAttenuation (which previously silenced arena SFX at 23-35 m).
    ma_sound_set_spatialization_enabled(&V.Sound, MA_FALSE);
    if (bSpatial3D)
    {
        const auto Att = ComputeSpatialAttenuation(ListenerPos, ListenerForward, ListenerUp, WorldPos, 150.0f, MaxDistanceCm);
        const float Gain = std::max(std::clamp(MinGain, 0.0f, 1.0f), Att.Gain);
        ma_sound_set_pan(&V.Sound, std::clamp(Att.Pan * 0.55f, -0.8f, 0.8f));
        ma_sound_set_volume(&V.Sound, std::clamp(Volume, 0.0f, 2.0f) * Gain);
    }
    else
    {
        ma_sound_set_pan(&V.Sound, 0.0f);
        ma_sound_set_volume(&V.Sound, std::clamp(Volume, 0.0f, 2.0f));
    }
    ma_sound_start(&V.Sound);
    return true;
#else
    (void)Volume; (void)bSpatial3D; (void)WorldPos; (void)MaxDistanceCm; (void)MinGain;
    return false;
#endif
}

void FAudioSystem::Tick(float DeltaSec)
{
    if (!bInitialized) return;
    if (BgmCrossFadeBlend < 1.0f && BgmCrossFadeDuration > 0.001f)
    {
        BgmCrossFadeBlend = std::min(1.0f, BgmCrossFadeBlend + std::max(0.0f, DeltaSec) / BgmCrossFadeDuration);
    }
#if defined(UNICORN_HAS_MINIAUDIO) && UNICORN_HAS_MINIAUDIO
    if (Impl && Impl->bEngineInit)
    {
        const uint32 Cur = Impl->ActiveBgmSlot;
        const uint32 Prev = 1u - Cur;
        if (Impl->bBgmLoaded[Cur])
        {
            ma_sound_set_volume(&Impl->BgmSlots[Cur], BgmTargetVolume * BgmCrossFadeBlend);
        }
        if (Impl->bBgmLoaded[Prev])
        {
            ma_sound_set_volume(&Impl->BgmSlots[Prev], PrevBgmVolume * (1.0f - BgmCrossFadeBlend));
            if (BgmCrossFadeBlend >= 0.999f)
            {
                ma_sound_stop(&Impl->BgmSlots[Prev]);
            }
        }
        uint32 ActiveCount = 0;
        for (auto& V : Impl->SfxPool)
        {
            if (V.bLoaded && ma_sound_is_playing(&V.Sound)) ++ActiveCount;
        }
        ActiveSfxVoices = ActiveCount;
    }
#endif
}

FSpatialAttenuation FAudioSystem::ComputeSpatialAttenuation(
    const FVector& ListenerPos,
    const FVector& ListenerForward,
    const FVector& ListenerUp,
    const FVector& SourcePos,
    float MinDistanceCm,
    float MaxDistanceCm)
{
    FSpatialAttenuation Out;
    const FVector ToSrc = SourcePos - ListenerPos;
    const float Dist = ToSrc.Size();
    const float MinD = std::max(1.0f, MinDistanceCm);
    const float MaxD = std::max(MinD + 1.0f, MaxDistanceCm);

    if (Dist <= MinD)
    {
        Out.Gain = 1.0f;
    }
    else if (Dist >= MaxD)
    {
        Out.Gain = 0.0f;
    }
    else
    {
        const float T = (Dist - MinD) / (MaxD - MinD);
        Out.Gain = (1.0f - T) * (1.0f - T);
    }

    if (Dist > 1e-3f)
    {
        const FVector Right = FVector::CrossProduct(ListenerForward, ListenerUp).GetSafeNormal();
        Out.Pan = std::clamp(FVector::DotProduct(ToSrc * (1.0f / Dist), Right), -1.0f, 1.0f);
    }
    return Out;
}
