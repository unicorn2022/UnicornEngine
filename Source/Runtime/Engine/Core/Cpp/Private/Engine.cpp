#include "Engine.h"
#include "GPUDrivenVisibilityPass.h"
#include "AssetImporter.h"
#include "HAL/TaskGraph.h"
#include "Localization/LocalizationManager.h"
#include "ShaderCompiler.h"
#include "Misc/Paths.h"

#include <SDL.h>
#ifdef _WIN32
#include <SDL_syswm.h>
#endif
#include <SDL_vulkan.h>
#ifdef _WIN32
#include <windows.h>
#include <combaseapi.h>
#include <mfapi.h>
#include <mfidl.h>
#include <mfreadwrite.h>
#include <wrl/client.h>
#endif
#ifdef __EMSCRIPTEN__
#include <emscripten.h>
#endif
#include <atomic>
#include <fstream>
#include <mutex>
#include <sstream>
#include <thread>
#include <vector>

struct UEngine::FBgmPlaybackState
{
    std::mutex DeviceMutex;
    SDL_AudioDeviceID DeviceId = 0;
    std::vector<int16_t> PcmInterleaved;
    std::vector<float> WaveformPeaks;
    FString TrackName;
    std::atomic<size_t> SampleCursor{ 0 };
    std::atomic<bool> bReady{ false };
    std::atomic<bool> bPaused{ false };
    std::atomic<bool> bCancel{ false };
    double DurationSec = 0.0;
    float Gain = 0.65f;
    std::thread DecodeThread;
};

namespace
{
    void BgmAudioCallback(void* UserData, Uint8* Stream, int Len)
    {
        auto* State = static_cast<UEngine::FBgmPlaybackState*>(UserData);
        if (!State || !State->bReady.load(std::memory_order_acquire) ||
            State->bPaused.load(std::memory_order_acquire) || State->PcmInterleaved.empty())
        {
            std::memset(Stream, 0, static_cast<size_t>(Len));
            return;
        }
        int16_t* Out = reinterpret_cast<int16_t*>(Stream);
        const size_t TotalOutSamples = static_cast<size_t>(Len) / sizeof(int16_t);
        const size_t PcmCount = State->PcmInterleaved.size();
        const int16_t* Pcm = State->PcmInterleaved.data();
        const float Gain = State->Gain;
        size_t Cursor = State->SampleCursor.load(std::memory_order_relaxed);

        for (size_t i = 0; i < TotalOutSamples; ++i)
        {
            const float V = static_cast<float>(Pcm[Cursor]) * Gain;
            Out[i] = static_cast<int16_t>(std::clamp(V, -32768.0f, 32767.0f));
            ++Cursor;
            if (Cursor >= PcmCount)
            {
                Cursor = 0;
            }
        }
        State->SampleCursor.store(Cursor, std::memory_order_relaxed);
    }

#ifdef _WIN32
    bool DecodeAudioFileToPcm48kStereo(
        const std::wstring& WPath,
        std::vector<int16_t>& OutPcm,
        std::atomic<bool>& bCancel)
    {
        using Microsoft::WRL::ComPtr;
        const HRESULT CoHr = CoInitializeEx(nullptr, COINIT_MULTITHREADED);
        const bool bShouldCoUninit = SUCCEEDED(CoHr);
        const HRESULT MfHr = MFStartup(MF_VERSION);
        if (FAILED(MfHr))
        {
            if (bShouldCoUninit) CoUninitialize();
            return false;
        }

        bool bOk = false;
        {
            ComPtr<IMFSourceReader> Reader;
            if (SUCCEEDED(MFCreateSourceReaderFromURL(WPath.c_str(), nullptr, &Reader)) && Reader)
            {
                Reader->SetStreamSelection(static_cast<DWORD>(MF_SOURCE_READER_ALL_STREAMS), FALSE);
                Reader->SetStreamSelection(static_cast<DWORD>(MF_SOURCE_READER_FIRST_AUDIO_STREAM), TRUE);

                ComPtr<IMFMediaType> OutType;
                if (SUCCEEDED(MFCreateMediaType(&OutType)) && OutType)
                {
                    OutType->SetGUID(MF_MT_MAJOR_TYPE, MFMediaType_Audio);
                    OutType->SetGUID(MF_MT_SUBTYPE, MFAudioFormat_PCM);
                    OutType->SetUINT32(MF_MT_AUDIO_NUM_CHANNELS, 2);
                    OutType->SetUINT32(MF_MT_AUDIO_SAMPLES_PER_SECOND, 48000);
                    OutType->SetUINT32(MF_MT_AUDIO_BITS_PER_SAMPLE, 16);
                    OutType->SetUINT32(MF_MT_AUDIO_BLOCK_ALIGNMENT, 4);
                    OutType->SetUINT32(MF_MT_AUDIO_AVG_BYTES_PER_SECOND, 48000 * 4);

                    if (SUCCEEDED(Reader->SetCurrentMediaType(
                            static_cast<DWORD>(MF_SOURCE_READER_FIRST_AUDIO_STREAM),
                            nullptr,
                            OutType.Get())))
                    {
                        OutPcm.clear();
                        OutPcm.reserve(48000u * 2u * 180u);
                        bOk = true;
                        while (!bCancel.load(std::memory_order_acquire))
                        {
                            DWORD StreamFlags = 0;
                            ComPtr<IMFSample> Sample;
                            const HRESULT Hr = Reader->ReadSample(
                                static_cast<DWORD>(MF_SOURCE_READER_FIRST_AUDIO_STREAM),
                                0, nullptr, &StreamFlags, nullptr, &Sample);
                            if (FAILED(Hr))
                            {
                                bOk = false;
                                break;
                            }
                            if ((StreamFlags & MF_SOURCE_READERF_ENDOFSTREAM) != 0)
                            {
                                break;
                            }
                            if (!Sample)
                            {
                                continue;
                            }
                            ComPtr<IMFMediaBuffer> Buffer;
                            if (SUCCEEDED(Sample->ConvertToContiguousBuffer(&Buffer)) && Buffer)
                            {
                                BYTE* Data = nullptr;
                                DWORD CurLen = 0;
                                if (SUCCEEDED(Buffer->Lock(&Data, nullptr, &CurLen)) && Data && CurLen > 0)
                                {
                                    const size_t SampleCount = static_cast<size_t>(CurLen) / sizeof(int16_t);
                                    const int16_t* Src = reinterpret_cast<const int16_t*>(Data);
                                    OutPcm.insert(OutPcm.end(), Src, Src + SampleCount);
                                    Buffer->Unlock();
                                }
                            }
                        }
                        if (bCancel.load(std::memory_order_acquire) || OutPcm.empty())
                        {
                            bOk = false;
                        }
                    }
                }
            }
        }

        MFShutdown();
        if (bShouldCoUninit) CoUninitialize();
        return bOk;
    }
#endif
}

UEngine::UEngine() = default;

UEngine::~UEngine()
{
    StopSceneBGM();
}

void UEngine::StopSceneBGM()
{
    if (BgmState)
    {
        BgmState->bCancel.store(true, std::memory_order_release);
        BgmState->bReady.store(false, std::memory_order_release);
        if (BgmState->DecodeThread.joinable())
        {
            BgmState->DecodeThread.join();
        }
        if (BgmState->DeviceId != 0)
        {
            SDL_PauseAudioDevice(BgmState->DeviceId, 1);
            SDL_CloseAudioDevice(BgmState->DeviceId);
            BgmState->DeviceId = 0;
        }
        BgmState->PcmInterleaved.clear();
        BgmState.reset();
    }
    ActiveBgmPath.clear();
}

void UEngine::UpdateSceneBGM(const UWorld* World)
{
    if (InitParams.SmokeFrames > 0)
    {
        return;
    }
#ifdef _WIN32
    if (!bAudioSubsystemReady)
    {
        return;
    }
    if (!World || World->BgmRelativePath.empty())
    {
        StopSceneBGM();
        return;
    }
    std::error_code Ec;
    std::filesystem::path P(World->BgmRelativePath);
    if (!P.is_absolute() && !World->SceneDirectory.empty())
    {
        P = std::filesystem::path(World->SceneDirectory) / P;
    }
    if (!std::filesystem::exists(P, Ec))
    {
        UNICORN_LOG(LogTemp, Warning, "未找到场景 BGM 文件: %s", P.generic_string().c_str());
        StopSceneBGM();
        return;
    }
    const FString Resolved = std::filesystem::weakly_canonical(P, Ec).generic_string();
    const FString TargetKey = Ec ? P.generic_string() : Resolved;
    if (TargetKey == ActiveBgmPath)
    {
        return;
    }
    StopSceneBGM();

    const int WLen = MultiByteToWideChar(CP_UTF8, 0, TargetKey.c_str(), -1, nullptr, 0);
    if (WLen <= 1) return;
    std::wstring WPath(static_cast<size_t>(WLen), L'\0');
    MultiByteToWideChar(CP_UTF8, 0, TargetKey.c_str(), -1, WPath.data(), WLen);
    WPath.pop_back();

    auto NewState = std::make_unique<FBgmPlaybackState>();
    NewState->TrackName = std::filesystem::path(TargetKey).filename().string();
    NewState->bPaused.store(bBgmSuspended, std::memory_order_release);
    FBgmPlaybackState* RawState = NewState.get();
    ActiveBgmPath = TargetKey;
    BgmState = std::move(NewState);

    RawState->DecodeThread = std::thread([RawState, WPath = std::move(WPath), TargetKey]() {
        std::vector<int16_t> Decoded;
        if (!DecodeAudioFileToPcm48kStereo(WPath, Decoded, RawState->bCancel))
        {
            if (!RawState->bCancel.load(std::memory_order_acquire))
            {
                UNICORN_LOG(LogTemp, Warning, "Media Foundation 解码场景 BGM 失败: %s", TargetKey.c_str());
            }
            return;
        }
        if (RawState->bCancel.load(std::memory_order_acquire))
        {
            return;
        }

        const size_t SampleCount = Decoded.size();
        const double DurationSec = static_cast<double>(SampleCount) / (48000.0 * 2.0);
        // Precompute 512 normalized stereo-peak envelope bins (< 3ms, read-only thereafter)
        constexpr size_t NumBins = 512u;
        std::vector<float> Peaks(NumBins, 0.0f);
        const size_t TotalFrames = SampleCount / 2u;
        if (TotalFrames > 0u)
        {
            float MaxPeak = 1e-4f;
            for (size_t bi = 0; bi < NumBins; ++bi)
            {
                const size_t F0 = (bi * TotalFrames) / NumBins;
                const size_t F1 = std::max(F0 + 1u, ((bi + 1u) * TotalFrames) / NumBins);
                const size_t Step = std::max<size_t>(1u, (F1 - F0) / 128u);
                float BinMax = 0.0f;
                for (size_t fi = F0; fi < F1; fi += Step)
                {
                    const float L = std::abs(static_cast<float>(Decoded[fi * 2u])) / 32768.0f;
                    const float R = std::abs(static_cast<float>(Decoded[fi * 2u + 1u])) / 32768.0f;
                    BinMax = std::max(BinMax, std::max(L, R));
                }
                Peaks[bi] = BinMax;
                MaxPeak = std::max(MaxPeak, BinMax);
            }
            const float InvMax = 1.0f / MaxPeak;
            for (float& V : Peaks) V = std::clamp(V * InvMax, 0.03f, 1.0f);
        }
        RawState->WaveformPeaks = std::move(Peaks);
        RawState->PcmInterleaved = std::move(Decoded);
        RawState->DurationSec = DurationSec;
        RawState->SampleCursor.store(0, std::memory_order_relaxed);

        SDL_AudioSpec Desired{};
        Desired.freq = 48000;
        Desired.format = AUDIO_S16SYS;
        Desired.channels = 2;
        Desired.samples = 2048;
        Desired.callback = BgmAudioCallback;
        Desired.userdata = RawState;

        SDL_AudioSpec Obtained{};
        const SDL_AudioDeviceID Dev = SDL_OpenAudioDevice(nullptr, 0, &Desired, &Obtained, 0);
        if (Dev == 0)
        {
            UNICORN_LOG(LogTemp, Warning, "SDL_OpenAudioDevice 失败: %s", SDL_GetError());
            return;
        }
        {
            std::lock_guard<std::mutex> Lock(RawState->DeviceMutex);
            if (RawState->bCancel.load(std::memory_order_acquire))
            {
                SDL_CloseAudioDevice(Dev);
                return;
            }
            RawState->DeviceId = Dev;
            RawState->bReady.store(true, std::memory_order_release);
            if (!RawState->bPaused.load(std::memory_order_acquire))
            {
                SDL_PauseAudioDevice(Dev, 0);
            }
        }
        UNICORN_LOG(LogTemp, Display,
            "已通过 Media Foundation + SDL2 Audio 独立线程循环播放 BGM: %s (48000 Hz, 2ch, %.2fs, %zu 样本)",
            TargetKey.c_str(), DurationSec, SampleCount);
    });
#endif
}

double UEngine::GetSceneBgmTimeSeconds() const
{
    if (!BgmState || !BgmState->bReady.load(std::memory_order_acquire) || BgmState->PcmInterleaved.empty())
    {
        return -1.0;
    }
    const size_t Cursor = BgmState->SampleCursor.load(std::memory_order_relaxed);
    return static_cast<double>(Cursor) / (48000.0 * 2.0);
}

double UEngine::GetSceneBgmDurationSeconds() const
{
    if (!BgmState || !BgmState->bReady.load(std::memory_order_acquire))
    {
        return 0.0;
    }
    return BgmState->DurationSec;
}

FSceneBgmStatus UEngine::GetSceneBgmStatus() const
{
    FSceneBgmStatus Out;
    if (!BgmState)
    {
        if (ActiveWorld && !ActiveWorld->BgmRelativePath.empty())
        {
            Out.bHasBgm = true;
            Out.TrackName = std::filesystem::path(ActiveWorld->BgmRelativePath).filename().string();
        }
        return Out;
    }
    Out.bHasBgm = true;
    Out.TrackName = BgmState->TrackName;
    if (BgmState->bReady.load(std::memory_order_acquire) && !BgmState->PcmInterleaved.empty())
    {
        Out.bReady = true;
        Out.bPlaying = !BgmState->bPaused.load(std::memory_order_acquire);
        const size_t Cursor = BgmState->SampleCursor.load(std::memory_order_relaxed);
        Out.CurrentTimeSec = static_cast<float>(static_cast<double>(Cursor) / (48000.0 * 2.0));
        Out.DurationSec = static_cast<float>(BgmState->DurationSec);
        Out.WaveformPeaks = &BgmState->WaveformPeaks;
    }
    return Out;
}

void UEngine::SeekSceneBGM(double TimeSec)
{
    if (!BgmState || !BgmState->bReady.load(std::memory_order_acquire) || BgmState->PcmInterleaved.empty())
    {
        return;
    }
    const size_t TotalFrames = BgmState->PcmInterleaved.size() / 2u;
    if (TotalFrames == 0u) return;
    const double Clamped = std::max(0.0, TimeSec);
    size_t TargetFrame = static_cast<size_t>(Clamped * 48000.0) % TotalFrames;
    BgmState->SampleCursor.store(TargetFrame * 2u, std::memory_order_relaxed);
}

void UEngine::SetSceneBgmSuspended(bool bSuspended)
{
    bBgmSuspended = bSuspended;
    if (!BgmState)
    {
        return;
    }
    const bool bSeqPaused = !bSuspended &&
        ActiveWorld &&
        ActiveWorld->AnimationSequence.HasAnyTracks() &&
        !ActiveWorld->AnimationSequence.bPlaying;
    std::lock_guard<std::mutex> Lock(BgmState->DeviceMutex);
    BgmState->bPaused.store(bSuspended || bSeqPaused, std::memory_order_release);
    if (BgmState->DeviceId != 0)
    {
        SDL_PauseAudioDevice(BgmState->DeviceId, bSuspended ? 1 : 0);
    }
}

void UEngine::SyncSceneBGMWithSequence(UWorld* World, bool bUserScrubbed)
{
    if (bBgmSuspended || InitParams.SmokeFrames > 0 || !World || !BgmState || !bAudioSubsystemReady)
    {
        return;
    }
    if (!World->AnimationSequence.HasAnyTracks() || World->BgmRelativePath.empty())
    {
        return;
    }

    auto& Seq = World->AnimationSequence;
    const bool bReady = BgmState->bReady.load(std::memory_order_acquire);
    if (!bReady)
    {
        // Hold sequence at t=0 until BGM decoding finishes so beat 1 starts 1:1 in sync
        if (Seq.bPlaying && Seq.CurrentTime < 0.05f)
        {
            Seq.CurrentTime = 0.0f;
            Seq.EvaluateAndApply(*World, 0.0f);
        }
        return;
    }

    const double BgmDur = BgmState->DurationSec;
    const bool bSameLength = (BgmDur > 1.0 && std::abs(static_cast<double>(Seq.Duration) - BgmDur) < 3.0);

    // Mirror pause/play state to audio callback
    BgmState->bPaused.store(!Seq.bPlaying, std::memory_order_release);

    if (bUserScrubbed)
    {
        SeekSceneBGM(static_cast<double>(Seq.CurrentTime));
        return;
    }

    if (Seq.bPlaying && bSameLength && std::abs(Seq.PlaybackRate - 1.0f) < 1e-3f)
    {
        const double BgmTime = GetSceneBgmTimeSeconds();
        if (BgmTime >= 0.0)
        {
            const double Drift = std::abs(static_cast<double>(Seq.CurrentTime) - BgmTime);
            const double WrapDrift = std::min(Drift, std::abs(Drift - BgmDur));
            if (WrapDrift > 0.35 && Drift < BgmDur - 0.5)
            {
                // External jump detected (e.g., timeline click/scrub) -> snap audio to sequence
                SeekSceneBGM(static_cast<double>(Seq.CurrentTime));
            }
            else
            {
                // Lock visual animation strictly to the real-time SDL2 audio clock (zero drift!)
                Seq.CurrentTime = std::clamp(static_cast<float>(BgmTime), 0.0f, Seq.Duration);
                Seq.EvaluateAndApply(*World, Seq.CurrentTime);
            }
        }
    }
}

float UEngine::GetWindowDpiScale() const
{
#ifdef _WIN32
    if (Window)
    {
        SDL_SysWMinfo WmInfo{};
        SDL_VERSION(&WmInfo.version);
        if (SDL_GetWindowWMInfo(Window, &WmInfo) && WmInfo.subsystem == SDL_SYSWM_WINDOWS)
        {
            const UINT Dpi = GetDpiForWindow(WmInfo.info.win.window);
            if (Dpi > 0)
            {
                return std::clamp(static_cast<float>(Dpi) / 96.0f, 1.0f, 3.0f);
            }
        }
    }
#endif
    return 1.0f;
}

void UEngine::ApplyWindowIcon(SDL_Window* InWindow)
{
#ifdef _WIN32
    SDL_SysWMinfo WmInfo{};
    SDL_VERSION(&WmInfo.version);
    if (SDL_GetWindowWMInfo(InWindow, &WmInfo) && WmInfo.subsystem == SDL_SYSWM_WINDOWS)
    {
        HWND Hwnd = WmInfo.info.win.window;
        HINSTANCE HInst = GetModuleHandleW(nullptr);
        HICON BigIcon = static_cast<HICON>(LoadImageW(HInst, MAKEINTRESOURCEW(101), IMAGE_ICON, 256, 256, LR_DEFAULTCOLOR));
        HICON SmallIcon = static_cast<HICON>(LoadImageW(HInst, MAKEINTRESOURCEW(101), IMAGE_ICON, 32, 32, LR_DEFAULTCOLOR));
        if (BigIcon)   SendMessageW(Hwnd, WM_SETICON, ICON_BIG,   reinterpret_cast<LPARAM>(BigIcon));
        if (SmallIcon) SendMessageW(Hwnd, WM_SETICON, ICON_SMALL, reinterpret_cast<LPARAM>(SmallIcon));
    }
#else
    (void)InWindow;
#endif
}

EPixelFormat UEngine::GetPipelineOutputFormat() const
{
    return VulkanRHI.GetViewport()->GetCurrentBackBuffer()->GetDesc().Format;
}

void UEngine::ResetAllTransientPools()
{
    for (uint32 i = 0; i < GMaxFramesInFlight; ++i)
    {
        TransientPools[i].ResetAll();
        TransientBufferPools[i].ResetAll();
    }
}

uint64 UEngine::GetTransientPoolPeakBytes() const
{
    uint64 Total = 0;
    for (uint32 i = 0; i < GMaxFramesInFlight; ++i)
    {
        Total += TransientPools[i].GetTransientPeakBytes() + TransientBufferPools[i].GetTransientPeakBytes();
    }
    return Total;
}

uint32 UEngine::GetTransientTexturePoolEntryCount() const
{
    uint32 Total = 0;
    for (uint32 i = 0; i < GMaxFramesInFlight; ++i)
    {
        Total += TransientPools[i].GetEntryCount();
    }
    return Total;
}

uint32 UEngine::GetTransientBufferPoolEntryCount() const
{
    uint32 Total = 0;
    for (uint32 i = 0; i < GMaxFramesInFlight; ++i)
    {
        Total += TransientBufferPools[i].GetEntryCount();
    }
    return Total;
}

bool UEngine::HandleEvent(const SDL_Event& Ev)
{
    if (Ev.type == SDL_QUIT || (Ev.type == SDL_KEYDOWN && Ev.key.keysym.sym == SDLK_ESCAPE))
    {
        bRunning = false;
        return true;
    }
    if (Ev.type == SDL_KEYDOWN && Ev.key.repeat == 0 && InitParams.SmokeFrames == 0 && Window)
    {
        const bool bAltEnter = (Ev.key.keysym.sym == SDLK_RETURN || Ev.key.keysym.sym == SDLK_KP_ENTER) &&
                               ((Ev.key.keysym.mod & KMOD_ALT) != 0);
        if (Ev.key.keysym.sym == SDLK_F11 || bAltEnter)
        {
            const Uint32 Flags = SDL_GetWindowFlags(Window);
            const bool bIsFull = (Flags & SDL_WINDOW_FULLSCREEN_DESKTOP) != 0 || (Flags & SDL_WINDOW_FULLSCREEN) != 0;
            SDL_SetWindowFullscreen(Window, bIsFull ? 0u : SDL_WINDOW_FULLSCREEN_DESKTOP);
            return true;
        }
    }
    if (Ev.type == SDL_WINDOWEVENT && Ev.window.event == SDL_WINDOWEVENT_SIZE_CHANGED)
    {
        int DrawW = 0;
        int DrawH = 0;
        SDL_Vulkan_GetDrawableSize(Window, &DrawW, &DrawH);
        if (DrawW > 0 && DrawH > 0)
        {
            const FIntPoint CurSize = VulkanRHI.GetViewport()->GetSize();
            if (DrawW != CurSize.X || DrawH != CurSize.Y)
            {
                FRenderThread::Get().Flush();
                ResetAllTransientPools();
                VulkanRHI.GetViewport()->Resize(static_cast<uint32>(DrawW), static_cast<uint32>(DrawH));
            }
        }
        return true;
    }
    return false;
}

void UEngine::UpdateCameraInput(UWorld& World, float DeltaSec, bool bAllowWASD)
{
    if (!bAllowWASD)
    {
        return;
    }
    const uint8* Keys = SDL_GetKeyboardState(nullptr);
    const float Sprint = (Keys[SDL_SCANCODE_LSHIFT] || Keys[SDL_SCANCODE_RSHIFT]) ? 3.0f : 1.0f;
    const float MoveSpeed = World.Camera.MoveSpeed * Sprint * DeltaSec;
    const float YawRad = DegreesToRadians(World.Camera.YawDeg);
    const float PitchRad = DegreesToRadians(World.Camera.PitchDeg);
    const FVector Fwd(
        std::cos(PitchRad) * std::cos(YawRad),
        std::cos(PitchRad) * std::sin(YawRad),
        std::sin(PitchRad));
    const FVector Right = FVector::CrossProduct(FVector::UpVector(), Fwd).GetSafeNormal();
    if (Keys[SDL_SCANCODE_W]) World.Camera.Position = World.Camera.Position + Fwd * MoveSpeed;
    if (Keys[SDL_SCANCODE_S]) World.Camera.Position = World.Camera.Position - Fwd * MoveSpeed;
    if (Keys[SDL_SCANCODE_D]) World.Camera.Position = World.Camera.Position + Right * MoveSpeed;
    if (Keys[SDL_SCANCODE_A]) World.Camera.Position = World.Camera.Position - Right * MoveSpeed;
    if (Keys[SDL_SCANCODE_E]) World.Camera.Position = World.Camera.Position + FVector::UpVector() * MoveSpeed;
    if (Keys[SDL_SCANCODE_Q]) World.Camera.Position = World.Camera.Position - FVector::UpVector() * MoveSpeed;
}

FEngineInitParams UEngine::ParseCommandLine(int Argc, char** Argv, bool bIsEditor)
{
    FEngineInitParams P;
    if (bIsEditor)
    {
        P.WindowTitle = "UnicornEngine Editor";
        P.InitialW = 1600;
        P.InitialH = 900;
        P.bStartMaximized = true;
    }
    else
    {
        P.WindowTitle = "UnicornEngine Game";
    }
    for (int i = 1; i < Argc; ++i)
    {
        if (std::strcmp(Argv[i], "--camera-sweep") == 0) { P.bCameraSweep = true; continue; }
        if (std::strcmp(Argv[i], "--play-sequence") == 0) { P.bPlaySequence = true; continue; }
        if (std::strcmp(Argv[i], "--stress-hot-switch") == 0) { P.bStressHotSwitch = true; continue; }
        if (std::strcmp(Argv[i], "--no-mesh-shader") == 0) { P.bNoMeshShader = true; continue; }
        if (std::strcmp(Argv[i], "--skip-splash") == 0) { P.bSkipSplash = true; continue; }
        if (std::strcmp(Argv[i], "--fullscreen") == 0) { P.bFullscreenDesktop = true; continue; }
        if (std::strcmp(Argv[i], "--windowed") == 0) { P.bFullscreenDesktop = false; continue; }
        if (std::strcmp(Argv[i], "--pie") == 0)
        {
            P.bPIEMode = true;
            P.WindowTitle = "UnicornEngine [PIE] | 右键+WASD漫游 | ESC:菜单";
            continue;
        }
        if (i + 1 >= Argc) break;
        if (std::strcmp(Argv[i], "--smoke-frames") == 0) P.SmokeFrames = static_cast<uint32>(std::max(1, std::atoi(Argv[++i])));
        else if (std::strcmp(Argv[i], "--scene") == 0) P.ScenePath = Argv[++i];
        else if (std::strcmp(Argv[i], "--save-scene") == 0) P.ExportScenePath = Argv[++i];
        else if (std::strcmp(Argv[i], "--model") == 0) P.ModelPath = Argv[++i];
        else if (std::strcmp(Argv[i], "--visibility") == 0) P.VisibilityOverride = Argv[++i];
        else if (std::strcmp(Argv[i], "--lighting") == 0) P.LightingOverride = Argv[++i];
        else if (std::strcmp(Argv[i], "--gi") == 0) P.GIOverride = Argv[++i];
        else if (std::strcmp(Argv[i], "--gi-res-scale") == 0) P.GIResScaleOverride = Argv[++i];
        else if (std::strcmp(Argv[i], "--denoiser") == 0) P.DenoiserOverride = Argv[++i];
        else if (std::strcmp(Argv[i], "--taa") == 0) P.TAAOverride = Argv[++i];
        else if (std::strcmp(Argv[i], "--dlss-quality") == 0) P.DLSSQualityOverride = Argv[++i];
        else if (std::strcmp(Argv[i], "--rdg-aliasing") == 0) P.RDGAliasingOverride = Argv[++i];
        else if (std::strcmp(Argv[i], "--shadow-cull-mode") == 0) P.ShadowCullModeOverride = Argv[++i];
        else if (std::strcmp(Argv[i], "--pipeline") == 0) P.PipelineModeOverride = Argv[++i];
        else if (std::strcmp(Argv[i], "--pt-core") == 0) P.PTCoreOverride = Argv[++i];
        else if (std::strcmp(Argv[i], "--pt-accum") == 0) P.PTAccumOverride = Argv[++i];
        else if (std::strcmp(Argv[i], "--pt-denoiser") == 0) P.PTDenoiserOverride = Argv[++i];
        else if (std::strcmp(Argv[i], "--render-graph") == 0) P.RenderGraphOverride = Argv[++i];
        else if (std::strcmp(Argv[i], "--auto-exposure") == 0) P.AutoExposureOverride = Argv[++i];
        else if (std::strcmp(Argv[i], "--bloom") == 0) P.BloomOverride = Argv[++i];
        else if (std::strcmp(Argv[i], "--specular") == 0) P.SpecularOverride = Argv[++i];
        else if (std::strcmp(Argv[i], "--dof-aperture") == 0) P.DoFApertureOverride = std::strtof(Argv[++i], nullptr);
        else if (std::strcmp(Argv[i], "--dof-focus") == 0) P.DoFFocusOverride = std::strtof(Argv[++i], nullptr);
        else if (std::strcmp(Argv[i], "--pt-spp") == 0) P.PTSPP = static_cast<uint32>(std::clamp(std::atoi(Argv[++i]), 1, 16));
        else if (std::strcmp(Argv[i], "--pt-bounces") == 0) P.PTBounces = static_cast<uint32>(std::clamp(std::atoi(Argv[++i]), 1, 16));
        else if (std::strcmp(Argv[i], "--pt-accum-frames") == 0) P.PTAccumFrames = static_cast<uint32>(std::max(1, std::atoi(Argv[++i])));
        else if (std::strcmp(Argv[i], "--camera-preset") == 0) P.CameraPreset = std::atoi(Argv[++i]);
        else if (std::strcmp(Argv[i], "--camera-pos") == 0)
        {
            float CX = 0.0f, CY = 0.0f, CZ = 0.0f;
            if (std::sscanf(Argv[++i], "%f,%f,%f", &CX, &CY, &CZ) == 3)
            {
                P.bHasCameraOverride = true;
                P.CameraPosOverride = FVector(CX, CY, CZ);
            }
        }
        else if (std::strcmp(Argv[i], "--camera-rot") == 0)
        {
            float Yaw = 0.0f, Pitch = 0.0f;
            if (std::sscanf(Argv[++i], "%f,%f", &Yaw, &Pitch) == 2)
            {
                P.bHasCameraRotOverride = true;
                P.CameraYawOverride = Yaw;
                P.CameraPitchOverride = Pitch;
            }
        }
        else if (std::strcmp(Argv[i], "--inspect-pin") == 0) P.InspectPinOverride = Argv[++i];
        else if (std::strcmp(Argv[i], "--dump-frame") == 0) P.DumpFramePath = Argv[++i];
        else if (std::strcmp(Argv[i], "--width") == 0) P.InitialW = static_cast<uint32>(std::max(64, std::atoi(Argv[++i])));
        else if (std::strcmp(Argv[i], "--height") == 0) P.InitialH = static_cast<uint32>(std::max(64, std::atoi(Argv[++i])));
        else if (std::strcmp(Argv[i], "--instances") == 0) P.InstanceCount = static_cast<uint32>(std::max(1, std::atoi(Argv[++i])));
        else if (std::strcmp(Argv[i], "--lights") == 0) P.LightCount = static_cast<uint32>(std::clamp(std::atoi(Argv[++i]), 0, 1024));
        else if (std::strcmp(Argv[i], "--point-shadows") == 0) P.PointShadowCount = static_cast<uint32>(std::clamp(std::atoi(Argv[++i]), 0, 8));
        else if (std::strcmp(Argv[i], "--connect") == 0) P.ConnectHost = Argv[++i];
        else if (std::strcmp(Argv[i], "--host-port") == 0) P.HostPort = static_cast<uint16>(std::clamp(std::atoi(Argv[++i]), 1, 65535));
        else if (std::strcmp(Argv[i], "--start-screen") == 0) P.GameScreenOverride = Argv[++i];
    }
    return P;
}

int32 UEngine::Run(const FEngineInitParams& Params)
{
    FPaths::InitializeRuntimeRoot();
    InitParams = Params;
    if (InitParams.bNoMeshShader)
    {
        FGPUDrivenVisibilityPass::GForceDisableMeshShader = true;
    }
    SetCurrentThreadName("GameThread");
    GTIdHash = static_cast<uint32>(std::hash<std::thread::id>{}(std::this_thread::get_id()));

    // M18 Packaged Build: auto-read GameManifest.json beside the executable when CLI args omit overrides
    if (FPaths::IsPackagedBuild())
    {
        std::ifstream MF(FPaths::GameManifestPath(), std::ios::binary);
        if (MF.is_open())
        {
            std::ostringstream SS;
            SS << MF.rdbuf();
            const FString Text = SS.str();
            auto ReadStr = [&](const char* Key) -> FString {
                const FString Tok = FString("\"") + Key + "\"";
                size_t P = Text.find(Tok);
                if (P == FString::npos) return {};
                P = Text.find(':', P + Tok.size());
                if (P == FString::npos) return {};
                P = Text.find('"', P + 1);
                if (P == FString::npos) return {};
                size_t E = Text.find('"', P + 1);
                return (E == FString::npos) ? FString{} : Text.substr(P + 1, E - P - 1);
            };
            if (InitParams.ScenePath.empty() && InitParams.ModelPath.empty())
            {
                const FString DefScene = ReadStr("DefaultScene");
                if (!DefScene.empty())
                {
                    InitParams.ScenePath = (std::filesystem::path(FPaths::ProjectDir()) / DefScene).generic_string();
                }
            }
            if (InitParams.WindowTitle == "UnicornEngine Game (M4)" || InitParams.WindowTitle == "UnicornEngine Game")
            {
                const FString Title = ReadStr("WindowTitle");
                if (!Title.empty()) InitParams.WindowTitle = Title;
            }
        }
    }

    FLocalizationManager::Get().LoadDefaultEngineLanguages();
    FTaskGraph::Get().Initialize();

#ifdef _WIN32
#ifdef DPI_AWARENESS_CONTEXT_PER_MONITOR_AWARE_V2
    SetProcessDpiAwarenessContext(DPI_AWARENESS_CONTEXT_PER_MONITOR_AWARE_V2);
#else
    SetProcessDPIAware();
#endif
#endif

    const bool bWantAudio = (InitParams.SmokeFrames == 0);
    if (bWantAudio)
    {
        if (SDL_Init(SDL_INIT_VIDEO | SDL_INIT_AUDIO) == 0)
        {
            bAudioSubsystemReady = true;
        }
        else
        {
            UNICORN_LOG(LogTemp, Warning, "SDL_Init(VIDEO|AUDIO) 失败: %s，降级为无音频模式", SDL_GetError());
            bAudioSubsystemReady = false;
            if (SDL_Init(SDL_INIT_VIDEO) != 0)
            {
                UNICORN_LOG(LogTemp, Error, "SDL_Init 失败: %s", SDL_GetError());
                FTaskGraph::Get().Shutdown();
                return 1;
            }
        }
    }
    else if (SDL_Init(SDL_INIT_VIDEO) != 0)
    {
        UNICORN_LOG(LogTemp, Error, "SDL_Init 失败: %s", SDL_GetError());
        FTaskGraph::Get().Shutdown();
        return 1;
    }

    Uint32 WindowFlags = SDL_WINDOW_VULKAN | SDL_WINDOW_RESIZABLE | SDL_WINDOW_ALLOW_HIGHDPI;
    int WinW = static_cast<int>(InitParams.InitialW);
    int WinH = static_cast<int>(InitParams.InitialH);
    if (InitParams.SmokeFrames > 0)
    {
        WindowFlags |= SDL_WINDOW_HIDDEN;
    }
    else
    {
        SDL_Rect Usable{};
        if (SDL_GetDisplayUsableBounds(0, &Usable) == 0 && Usable.w > 0 && Usable.h > 0)
        {
            WinW = std::min(WinW, std::max(640, Usable.w - 32));
            WinH = std::min(WinH, std::max(480, Usable.h - 64));
        }
        if (InitParams.bFullscreenDesktop)
        {
            WindowFlags |= SDL_WINDOW_FULLSCREEN_DESKTOP;
        }
        else if (InitParams.bStartMaximized)
        {
            WindowFlags |= SDL_WINDOW_MAXIMIZED;
        }
    }

    Window = SDL_CreateWindow(
        InitParams.WindowTitle.c_str(),
        SDL_WINDOWPOS_CENTERED, SDL_WINDOWPOS_CENTERED,
        WinW, WinH,
        WindowFlags);
    if (!Window)
    {
        UNICORN_LOG(LogTemp, Error, "SDL_CreateWindow 失败: %s", SDL_GetError());
        SDL_Quit();
        FTaskGraph::Get().Shutdown();
        return 1;
    }
    ApplyWindowIcon(Window);

    int DrawW = 0;
    int DrawH = 0;
    SDL_Vulkan_GetDrawableSize(Window, &DrawW, &DrawH);
    if (DrawW <= 0 || DrawH <= 0)
    {
        DrawW = WinW;
        DrawH = WinH;
    }
    UNICORN_LOG(LogTemp, Display, "窗口创建完成: DPI 缩放=%.2fx | 物理绘图尺寸=%dx%d",
        GetWindowDpiScale(), DrawW, DrawH);

    if (!VulkanRHI.Initialize(Window, static_cast<uint32>(DrawW), static_cast<uint32>(DrawH), /*bEnableRHIThread=*/false))
    {
        UNICORN_LOG(LogTemp, Error, "VulkanRHI 初始化失败");
        SDL_DestroyWindow(Window);
        SDL_Quit();
        FTaskGraph::Get().Shutdown();
        return 2;
    }

    FShaderCompilerManager::Get().InitializeDefaultMappings();

    ActiveWorld = std::make_shared<UWorld>();
    bool bWorldLoaded = false;
    if (!ShouldLoadDefaultScene() && InitParams.ScenePath.empty() && InitParams.ModelPath.empty())
    {
        bWorldLoaded = true;
    }
    else if (!InitParams.ScenePath.empty())
    {
        bWorldLoaded = ActiveWorld->LoadSceneFromFile(InitParams.ScenePath, VulkanRHI);
    }
    else if (!InitParams.ModelPath.empty())
    {
        bWorldLoaded = ActiveWorld->LoadStaticMeshScene(InitParams.ModelPath, InitParams.InstanceCount, InitParams.LightCount, VulkanRHI);
    }
    else
    {
        const FString DefaultLuoTianyi = FPaths::ScenesDir() + "/LuoTianyiDate/LuoTianyiDate.uscene";
        const FString FallbackCornell = FPaths::ScenesDir() + "/CornellBox/CornellBox.uscene";
        const FString FallbackSponza = FPaths::ScenesDir() + "/Sponza/Sponza.uscene";
        const FString SubmoduleGltf = FPaths::ScenesDir() + "/Sponza/Assets/Sponza.gltf";
        const FString LegacySponza = FPaths::ContentDir() + "/Samples/Sponza/Sponza.gltf";
        if (std::filesystem::exists(DefaultLuoTianyi))
        {
            bWorldLoaded = ActiveWorld->LoadSceneFromFile(DefaultLuoTianyi, VulkanRHI);
        }
        else if (std::filesystem::exists(FallbackCornell))
        {
            bWorldLoaded = ActiveWorld->LoadSceneFromFile(FallbackCornell, VulkanRHI);
        }
        else if (std::filesystem::exists(FallbackSponza))
        {
            bWorldLoaded = ActiveWorld->LoadSceneFromFile(FallbackSponza, VulkanRHI);
        }
        else if (std::filesystem::exists(SubmoduleGltf))
        {
            bWorldLoaded = ActiveWorld->LoadStaticMeshScene(SubmoduleGltf, InitParams.InstanceCount, InitParams.LightCount, VulkanRHI);
        }
        else if (std::filesystem::exists(LegacySponza))
        {
            bWorldLoaded = ActiveWorld->LoadStaticMeshScene(LegacySponza, InitParams.InstanceCount, InitParams.LightCount, VulkanRHI);
        }
        else
        {
            bWorldLoaded = ActiveWorld->LoadStaticMeshScene(
                FPaths::ContentDir() + "/Samples/SampleScene.obj", InitParams.InstanceCount, InitParams.LightCount, VulkanRHI);
        }
    }

    if (!bWorldLoaded)
    {
        ActiveWorld.reset();
        VulkanRHI.Shutdown();
        SDL_DestroyWindow(Window);
        SDL_Quit();
        FTaskGraph::Get().Shutdown();
        return 3;
    }

    if (!InitParams.ExportScenePath.empty())
    {
        ActiveWorld->SaveSceneToFile(InitParams.ExportScenePath);
    }
    UpdateSceneBGM(ActiveWorld.get());

    GPUScene.UploadFromScene(VulkanRHI, ActiveWorld->Scene);

    if (!Pipeline.Initialize(VulkanRHI, GetPipelineOutputFormat()))
    {
        GPUScene.Shutdown();
        ActiveWorld->ClearGPUResources();
        ActiveWorld.reset();
        VulkanRHI.Shutdown();
        SDL_DestroyWindow(Window);
        SDL_Quit();
        FTaskGraph::Get().Shutdown();
        return 4;
    }

    if (!InitParams.RenderGraphOverride.empty())
    {
        Pipeline.LoadGraphAsset(InitParams.RenderGraphOverride);
    }
    if (!InitParams.VisibilityOverride.empty())
    {
        Pipeline.GetGraphAsset().SetStageImpl("Visibility",
            InitParams.VisibilityOverride == "forward" ? "ForwardVisibilityPass" : "GPUDrivenVisibilityPass");
    }
    if (!InitParams.LightingOverride.empty())
    {
        Pipeline.GetGraphAsset().SetStageImpl("DeferredLighting",
            InitParams.LightingOverride == "standard" ? "StandardDeferredLightingPass" : "ClusteredDeferredLightingPass");
    }
    if (!InitParams.GIOverride.empty())
    {
        if (InitParams.GIOverride == "off")
            Pipeline.GetGraphAsset().SetStageImpl("GlobalIllumination", "NullRenderPass");
        else if (InitParams.GIOverride == "ssgi")
            Pipeline.GetGraphAsset().SetStageImpl("GlobalIllumination", "SSGIPass");
        else if (InitParams.GIOverride == "ddgi")
            Pipeline.GetGraphAsset().SetStageImpl("GlobalIllumination", "DDGIPass");
        else if (InitParams.GIOverride == "restir")
            Pipeline.GetGraphAsset().SetStageImpl("GlobalIllumination", "ReSTIRGIPass");
        else
            Pipeline.GetGraphAsset().SetStageImpl("GlobalIllumination", "HybridGIPass");
    }
    if (!InitParams.GIResScaleOverride.empty())
    {
        if (InitParams.GIResScaleOverride == "half")         Pipeline.ReSTIRGIPass.ResolutionMode = EReSTIRGIResMode::Half;
        else if (InitParams.GIResScaleOverride == "third")   Pipeline.ReSTIRGIPass.ResolutionMode = EReSTIRGIResMode::Third;
        else if (InitParams.GIResScaleOverride == "quarter") Pipeline.ReSTIRGIPass.ResolutionMode = EReSTIRGIResMode::Quarter;
        else if (InitParams.GIResScaleOverride == "full")    Pipeline.ReSTIRGIPass.ResolutionMode = EReSTIRGIResMode::Full;
        else                                                 Pipeline.ReSTIRGIPass.ResolutionMode = EReSTIRGIResMode::Auto;
    }
    bool bLegacyDenoiserDLRR = false;
    if (!InitParams.DenoiserOverride.empty())
    {
        if (InitParams.DenoiserOverride == "off")
            Pipeline.GetGraphAsset().SetStageImpl("GIDenoiser", "NullRenderPass");
        else if (InitParams.DenoiserOverride == "relax")
            Pipeline.GetGraphAsset().SetStageImpl("GIDenoiser", "ReLAXDenoiserPass");
        else if (InitParams.DenoiserOverride == "bilateral")
            Pipeline.GetGraphAsset().SetStageImpl("GIDenoiser", "BilateralDenoiserPass");
        else if (InitParams.DenoiserOverride == "dlrr")
            bLegacyDenoiserDLRR = true;
        else
            Pipeline.GetGraphAsset().SetStageImpl("GIDenoiser", "SVGFDenoiserPass");
    }
    if (!InitParams.TAAOverride.empty())
    {
        if (InitParams.TAAOverride == "off")
            Pipeline.ApplyStageImplWithCoupling("TemporalAA", "NullRenderPass");
        else if (InitParams.TAAOverride == "dlss")
            Pipeline.ApplyStageImplWithCoupling("TemporalAA", "DLSSPass");
        else if (InitParams.TAAOverride == "dlrr")
            Pipeline.ApplyStageImplWithCoupling("TemporalAA", "DLRRDenoiserPass");
        else if (InitParams.TAAOverride == "tsr")
            Pipeline.ApplyStageImplWithCoupling("TemporalAA", "TSRPass");
        else
            Pipeline.ApplyStageImplWithCoupling("TemporalAA", "TAAPass");
    }
    if (bLegacyDenoiserDLRR)
    {
        // Preserve legacy CLI semantics (--denoiser dlrr [--taa dlss]) by promoting to unified TemporalAA=DLRRDenoiserPass
        Pipeline.ApplyStageImplWithCoupling("TemporalAA", "DLRRDenoiserPass");
    }
    if (!InitParams.DLSSQualityOverride.empty())
    {
        auto& DLSS = FNvidiaDLSSContext::Get();
        if (InitParams.DLSSQualityOverride == "dlaa") DLSS.SetQualityMode(EDLSSQualityMode::DLAA);
        else if (InitParams.DLSSQualityOverride == "balanced") DLSS.SetQualityMode(EDLSSQualityMode::Balanced);
        else if (InitParams.DLSSQualityOverride == "performance") DLSS.SetQualityMode(EDLSSQualityMode::Performance);
        else if (InitParams.DLSSQualityOverride == "ultraperformance") DLSS.SetQualityMode(EDLSSQualityMode::UltraPerformance);
        else DLSS.SetQualityMode(EDLSSQualityMode::Quality);
    }
    if (!InitParams.RDGAliasingOverride.empty())
    {
        FRDGBuilder::SetAliasingEnabled(InitParams.RDGAliasingOverride != "off");
    }
    if (!InitParams.ShadowCullModeOverride.empty())
    {
        if (InitParams.ShadowCullModeOverride == "parallel")
        {
            Pipeline.CascadedShadowPass.bUseGPUDriven = true;
            Pipeline.CascadedShadowPass.CullingContextMode = EShadowCullingContextMode::PerPassParallel;
        }
        else if (InitParams.ShadowCullModeOverride == "legacy")
        {
            Pipeline.CascadedShadowPass.bUseGPUDriven = false;
        }
        else
        {
            Pipeline.CascadedShadowPass.bUseGPUDriven = true;
            Pipeline.CascadedShadowPass.CullingContextMode = EShadowCullingContextMode::SharedSequential;
        }
    }
    if (!InitParams.PipelineModeOverride.empty())
    {
        if (InitParams.PipelineModeOverride == "pathtrace" || InitParams.PipelineModeOverride == "raytracing")
            Pipeline.GetGraphAsset().SetPipelineMode(ERenderPipelineMode::RayTracing);
        else
            Pipeline.GetGraphAsset().SetPipelineMode(ERenderPipelineMode::Rasterization);
    }
    if (!InitParams.PTCoreOverride.empty())
    {
        FString CoreImpl = "UnbiasedPathTracerPass";
        if (InitParams.PTCoreOverride == "direct")
            CoreImpl = "DirectRayTracingPass";
        else if (InitParams.PTCoreOverride == "restirpt" || InitParams.PTCoreOverride == "restir")
            CoreImpl = "ReSTIRPTPass";
        Pipeline.GetGraphAsset().SetStageImpl("RayTracingCore", CoreImpl);
    }
    if (!InitParams.PTAccumOverride.empty())
    {
        Pipeline.GetGraphAsset().SetStageImpl("RayTracingAccumulation",
            (InitParams.PTAccumOverride == "off") ? "NullRenderPass" : "ProgressiveAccumulationPass");
    }
    if (!InitParams.PTDenoiserOverride.empty())
    {
        FString DNImpl = "RayTracingSVGFDenoiserPass";
        if (InitParams.PTDenoiserOverride == "off")
            DNImpl = "NullRenderPass";
        else if (InitParams.PTDenoiserOverride == "reblur")
            DNImpl = "RayTracingReBLURDenoiserPass";
        else if (InitParams.PTDenoiserOverride == "dlrr")
            DNImpl = "RayTracingDLRRDenoiserPass";
        Pipeline.GetGraphAsset().SetStageImpl("RayTracingDenoiser", DNImpl);
    }
    if (!InitParams.AutoExposureOverride.empty())
    {
        Pipeline.GetGraphAsset().SetStageImpl("EyeAdaptation",
            (InitParams.AutoExposureOverride == "off") ? "NullRenderPass" : "AutoExposurePass");
    }
    if (!InitParams.BloomOverride.empty())
    {
        Pipeline.GetGraphAsset().SetStageImpl("SPDBloom",
            (InitParams.BloomOverride == "off") ? "NullRenderPass" : "SPDBloomPass");
    }
    if (!InitParams.SpecularOverride.empty())
    {
        Pipeline.GetGraphAsset().SetStageImpl("SpecularReflection",
            (InitParams.SpecularOverride == "off") ? "NullRenderPass" : "SpecularReflectionPass");
    }
    if (InitParams.DoFApertureOverride >= 0.0f)
    {
        Pipeline.AccumulationDoFPass.ApertureScale = InitParams.DoFApertureOverride;
    }
    if (InitParams.DoFFocusOverride > 0.0f)
    {
        Pipeline.AccumulationDoFPass.FocusDistanceCm = InitParams.DoFFocusOverride;
    }
    if (InitParams.PTSPP > 0)
    {
        Pipeline.UnbiasedPathTracerPass.SamplesPerPixel = std::clamp(InitParams.PTSPP, 1u, 16u);
        Pipeline.ReSTIRPTPass.SamplesPerPixel = std::clamp(InitParams.PTSPP, 1u, 8u);
    }
    if (InitParams.PTBounces > 0)
    {
        Pipeline.UnbiasedPathTracerPass.MaxBounces = std::clamp(InitParams.PTBounces, 1u, 16u);
        Pipeline.ReSTIRPTPass.MaxBounces = std::clamp(InitParams.PTBounces, 1u, 16u);
    }
    if (InitParams.PTAccumFrames > 0)
    {
        Pipeline.ProgressiveAccumPass.MaxAccumFrames = InitParams.PTAccumFrames;
        if (!InitParams.DumpFramePath.empty() && InitParams.SmokeFrames < InitParams.PTAccumFrames)
        {
            InitParams.SmokeFrames = InitParams.PTAccumFrames;
        }
    }

    if (InitParams.CameraPreset >= 0)
    {
        ActiveWorld->ApplyCameraPreset(InitParams.CameraPreset);
        ActiveWorld->UpdateSceneGraphAndSyncScene(0.0f, /*bAdvancePrevTransforms=*/false);
    }
    if (InitParams.bHasCameraOverride || InitParams.bHasCameraRotOverride)
    {
        if (InitParams.bHasCameraOverride)
        {
            ActiveWorld->Camera.Position = InitParams.CameraPosOverride;
        }
        if (InitParams.bHasCameraRotOverride)
        {
            ActiveWorld->Camera.YawDeg = InitParams.CameraYawOverride;
            ActiveWorld->Camera.PitchDeg = InitParams.CameraPitchOverride;
        }
        ActiveWorld->SyncCameraToNode();
        ActiveWorld->UpdateSceneGraphAndSyncScene(0.0f, /*bAdvancePrevTransforms=*/false);
    }

    if (!InitParams.DumpFramePath.empty() && InitParams.SmokeFrames == 0)
    {
        InitParams.SmokeFrames = 24;
    }

    if (InitParams.PointShadowCount > 0)
    {
        uint32 EnabledCount = 0;
        for (const auto& N : ActiveWorld->Nodes)
        {
            if (N && N->Type == ESceneNodeType::PointLight && EnabledCount < InitParams.PointShadowCount)
            {
                N->bCastShadow = true;
                ++EnabledCount;
            }
        }
        ActiveWorld->UpdateSceneGraphAndSyncScene(0.0f);
    }

    if (InitParams.bPlaySequence || (InitParams.bPIEMode && ActiveWorld->AnimationSequence.HasAnyTracks()))
    {
        ActiveWorld->AnimationSequence.bPlaying = true;
    }

    if (!OnPostInitialize())
    {
        OnPreShutdown();
        Pipeline.Shutdown();
        GPUScene.Shutdown();
        if (ActiveWorld) ActiveWorld->ClearGPUResources();
        ActiveWorld.reset();
        VulkanRHI.Shutdown();
        SDL_DestroyWindow(Window);
        SDL_Quit();
        FTaskGraph::Get().Shutdown();
        return 4;
    }

    FRenderThread::Get().Start();

    bRunning = true;
    uint64 FrameIndex = 0;
    auto StartTime = std::chrono::steady_clock::now();
    auto LastFrameTime = StartTime;
    bool bWasSuspended = false;

    while (bRunning)
    {
        SDL_Event Ev;
        while (SDL_PollEvent(&Ev))
        {
            HandleEvent(Ev);
        }
        if (!bRunning) break;

        if ((SDL_GetWindowFlags(Window) & SDL_WINDOW_MINIMIZED) != 0 || ShouldSuspendMainLoop())
        {
            const auto PauseNow = std::chrono::steady_clock::now();
            StartTime += (PauseNow - LastFrameTime);
            LastFrameTime = PauseNow;
            bWasSuspended = true;
            std::this_thread::sleep_for(std::chrono::milliseconds(16));
            continue;
        }

        const bool bDeterministicStep = !InitParams.DumpFramePath.empty();
        const float FixedDt = 1.0f / 60.0f;
        const auto Now = std::chrono::steady_clock::now();
        if (bWasSuspended && !bDeterministicStep)
        {
            StartTime += (Now - LastFrameTime);
            LastFrameTime = Now;
        }
        const float TimeSec = bDeterministicStep
            ? (static_cast<float>(FrameIndex) * FixedDt)
            : std::chrono::duration<float>(Now - StartTime).count();
        const float DeltaSec = bDeterministicStep
            ? FixedDt
            : (bWasSuspended ? 0.0f : std::min(0.1f, std::chrono::duration<float>(Now - LastFrameTime).count()));
        bWasSuspended = false;
        LastFrameTime = Now;
        if (DeltaSec > 0.0001f)
        {
            const float InstFps = 1.0f / DeltaSec;
            SmoothedFps = (FrameIndex < 2) ? InstFps : (SmoothedFps * 0.90f + InstFps * 0.10f);
        }

        if (VulkanRHI.GetViewport() && VulkanRHI.GetViewport()->NeedsResize())
        {
            int DrawW = 0, DrawH = 0;
            SDL_Vulkan_GetDrawableSize(Window, &DrawW, &DrawH);
            if (DrawW > 0 && DrawH > 0)
            {
                FRenderThread::Get().Flush();
                ResetAllTransientPools();
                VulkanRHI.GetViewport()->Resize(static_cast<uint32>(DrawW), static_cast<uint32>(DrawH));
            }
        }

        TickAndRenderFrame(DeltaSec, TimeSec, FrameIndex++);
        if (!bDeterministicStep && InitParams.SmokeFrames == 0 && ActiveWorld)
        {
            SyncSceneBGMWithSequence(ActiveWorld.get(), /*bUserScrubbed=*/false);
        }

        if (InitParams.SmokeFrames > 0 && FrameIndex >= InitParams.SmokeFrames)
        {
            bRunning = false;
        }
    }

    const auto ShutdownStart = std::chrono::steady_clock::now();
    StopSceneBGM();
    FRenderThread::Get().Stop();
    VulkanRHI.FlushRHIThread();
    VulkanRHI.WaitIdle();
    const float ShutdownMs = std::chrono::duration<float, std::milli>(std::chrono::steady_clock::now() - ShutdownStart).count();

    if (!InitParams.DumpFramePath.empty())
    {
        FRHITextureRef Target = GetDumpFrameTarget();
        TArray<uint8> RGBA8;
        bool bSaved = false;
        if (Target && VulkanRHI.ReadbackTexture2D(Target, RGBA8, ERHIAccess::SRVGraphics))
        {
            bSaved = FTextureImporter::SavePNG(
                InitParams.DumpFramePath,
                Target->GetDesc().Width,
                Target->GetDesc().Height,
                RGBA8.data());
        }
        if (bSaved)
        {
            UNICORN_LOG(LogTemp, Display, "已导出回归截图: %s (%ux%u)",
                InitParams.DumpFramePath.c_str(),
                Target->GetDesc().Width,
                Target->GetDesc().Height);
        }
        else
        {
            UNICORN_LOG(LogTemp, Error, "导出回归截图失败: %s", InitParams.DumpFramePath.c_str());
        }
    }

    const uint32 RTIdHash = FRenderThread::Get().GetThreadIdHash();
    const uint32 RHIIdHash = VulkanRHI.GetRHIThreadIdHash();
    const uint64 ValErrors = VulkanRHI.GetValidationErrorCount();
    uint64 VmaAllocBytes = 0, VmaUsageBytes = 0;
    VulkanRHI.GetGpuMemoryHeapBudget(VmaAllocBytes, VmaUsageBytes);
    FRHIMemoryStats MemStats{};
    VulkanRHI.GetMemoryStats(MemStats);

    UNICORN_LOG(LogTemp, Display,
        "显存汇总 | ExtBudget=%s | 专用显存=%.2f/%.2f GB (预算 %.2f GB) | VMA块=%.1f MB (对象 %.1f MB) | 贴图=%.1f MB 缓冲=%.1f MB (AS=%.1f MB) 别名堆=%.1f MB | GPUScene=%.1f MB | 共享=%.1f MB | RDG别名节省=%.2f MB",
        MemStats.bHasMemoryBudgetExt ? "YES" : "NO",
        static_cast<double>(MemStats.DeviceLocalUsageBytes) / (1024.0 * 1024.0 * 1024.0),
        static_cast<double>(MemStats.DeviceLocalTotalBytes) / (1024.0 * 1024.0 * 1024.0),
        static_cast<double>(MemStats.DeviceLocalBudgetBytes) / (1024.0 * 1024.0 * 1024.0),
        static_cast<double>(MemStats.VmaDeviceBlockBytes) / (1024.0 * 1024.0),
        static_cast<double>(MemStats.VmaDeviceAllocBytes) / (1024.0 * 1024.0),
        static_cast<double>(MemStats.LiveTextureBytes) / (1024.0 * 1024.0),
        static_cast<double>(MemStats.LiveBufferBytes) / (1024.0 * 1024.0),
        static_cast<double>(MemStats.LiveASBytes) / (1024.0 * 1024.0),
        static_cast<double>(MemStats.LiveAliasedHeapBytes) / (1024.0 * 1024.0),
        static_cast<double>(GPUScene.GetGpuPersistentBytes()) / (1024.0 * 1024.0),
        static_cast<double>(MemStats.HostVisibleUsageBytes) / (1024.0 * 1024.0),
        static_cast<double>(LastAliasedSavedBytes) / (1024.0 * 1024.0));

    UNICORN_LOG(LogTemp, Display,
        "管线汇总 | Visibility=%s Lighting=%s GI=%s | GT=%u RT=%u RHI=%u | 独立双线程=%s | 帧=%llu | 唯一模型=%u 唯一Meshlet=%u 场景实例=%u 簇实例=%u 光源=%u | 活跃Pass=%u 裁剪=%u | 瞬态显存峰值=%.2f MB (TexPool=%u BufPool=%u) | VMA物理显存=%.2f MB (使用=%.2f MB) | RDG别名=%s | RuntimeImmediateSubmits=%llu | SteadyBufCreates=%llu SteadyASCreates=%llu | RealGpuFrame=%.2f ms | 退出=%.2f ms | ValidationErrors=%llu",
        Pipeline.GetGraphAsset().GetStageImpl("Visibility").c_str(),
        Pipeline.GetGraphAsset().GetStageImpl("DeferredLighting").c_str(),
        Pipeline.GetGraphAsset().GetStageImpl("GlobalIllumination").c_str(),
        GTIdHash, RTIdHash, RHIIdHash,
        (GTIdHash != RTIdHash) ? "YES" : "NO",
        static_cast<unsigned long long>(VulkanRHI.GetCompletedFramesCount()),
        GPUScene.GetUniqueModelCount(),
        GPUScene.GetUniqueMeshletCount(),
        GPUScene.GetInstanceCount(),
        GPUScene.GetTotalMeshletInstances(),
        InitParams.LightCount,
        LastExecutedPasses, LastCulledPasses,
        static_cast<double>(GetTransientPoolPeakBytes()) / (1024.0 * 1024.0),
        GetTransientTexturePoolEntryCount(),
        GetTransientBufferPoolEntryCount(),
        static_cast<double>(VmaAllocBytes) / (1024.0 * 1024.0),
        static_cast<double>(VmaUsageBytes) / (1024.0 * 1024.0),
        FRDGBuilder::IsAliasingEnabled() ? "ON" : "OFF",
        static_cast<unsigned long long>(VulkanRHI.GetRuntimeImmediateSubmitCount()),
        static_cast<unsigned long long>(VulkanRHI.GetSteadyStateBufferCreateCount()),
        static_cast<unsigned long long>(VulkanRHI.GetSteadyStateASCreateCount()),
        VulkanRHI.GetLastFrameGpuTotalMs(),
        ShutdownMs,
        static_cast<unsigned long long>(ValErrors));

    {
        const FShadowCullStats SStats = Pipeline.CascadedShadowPass.GetLastCullStats();
        const char* ModeStr = !Pipeline.CascadedShadowPass.bUseGPUDriven
            ? "Legacy"
            : (Pipeline.CascadedShadowPass.CullingContextMode == EShadowCullingContextMode::PerPassParallel ? "PerPassParallel" : "SharedSequential");
        const char* PathStr = !Pipeline.CascadedShadowPass.bUseGPUDriven
            ? "CPU-Draw"
            : (Pipeline.CascadedShadowPass.IsUsingMeshShader() ? "MeshShader" : "DrawIndexedIndirectCount");
        FString TimingLine;
        float ShadowTotalMs = 0.0f;
        const char* ShadowNames[] = {
            "Shadow_ParallelCull", "Shadow_CSM_Clear",
            "Shadow_CSM_Cascade0", "Shadow_CSM_Cascade1", "Shadow_CSM_Cascade2", "Shadow_CSM_Cascade3",
            "Shadow_PointLight_0", "Shadow_PointLight_1", "Shadow_PointLight_2", "Shadow_PointLight_3",
            "Shadow_PointLight_4", "Shadow_PointLight_5", "Shadow_PointLight_6", "Shadow_PointLight_7"
        };
        for (const char* Name : ShadowNames)
        {
            float Ms = 0.0f;
            if (VulkanRHI.TryGetPassGpuTimeMs(Name, Ms))
            {
                ShadowTotalMs += Ms;
                char Buf[64]{};
                std::snprintf(Buf, sizeof(Buf), " %s=%.3fms", Name, Ms);
                TimingLine += Buf;
            }
        }
        UNICORN_LOG(LogTemp, Display,
            "阴影汇总 | Mode=%s Path=%s | Contexts=%u (%.3f MB) | TotalClusters=%u CSM=[%u,%u,%u,%u] | ShadowTotal=%.3fms |%s",
            ModeStr, PathStr, SStats.ContextCount,
            static_cast<double>(SStats.CullContextBytes) / (1024.0 * 1024.0),
            SStats.TotalClusters,
            SStats.CascadeVisible[0], SStats.CascadeVisible[1], SStats.CascadeVisible[2], SStats.CascadeVisible[3],
            ShadowTotalMs, TimingLine.c_str());
    }

    OnPreShutdown();
    ResetAllTransientPools();
    Pipeline.Shutdown();
    GPUScene.Shutdown();
    if (ActiveWorld) ActiveWorld->ClearGPUResources();
    ActiveWorld.reset();

    VulkanRHI.Shutdown();
    FTaskGraph::Get().Shutdown();
    SDL_DestroyWindow(Window);
    SDL_Quit();

    return (ValErrors == 0) ? 0 : 5;
}

void UGameEngine::SetGameMode(TUniquePtr<IGameMode> InGameMode)
{
    GameMode = std::move(InGameMode);
}

bool UGameEngine::ShouldLoadDefaultScene() const
{
    return GameMode ? GameMode->ShouldLoadDefaultScene() : true;
}

FGameModeContext UGameEngine::BuildGameModeContext()
{
    FGameModeContext Ctx;
    Ctx.Engine = this;
    Ctx.World = ActiveWorld.get();
    Ctx.RHI = &VulkanRHI;
    Ctx.GPUScene = &GPUScene;
    Ctx.Pipeline = &Pipeline;
    Ctx.Window = Window;
    Ctx.InitParams = &InitParams;
    Ctx.OutputFormat = GetPipelineOutputFormat();
    Ctx.DpiScale = GetWindowDpiScale();
    return Ctx;
}

void UGameEngine::UpdateSceneDrivenWindowTitle()
{
    if (!Window) return;
    if (GameMode && !GameMode->WantsDefaultSceneControls() && !InitParams.bPIEMode)
    {
        return;
    }
    const FString Prefix = InitParams.bPIEMode ? "UnicornEngine [PIE]" : "UnicornEngine";
    if (!ActiveWorld)
    {
        SDL_SetWindowTitle(Window, (Prefix + " | ESC:菜单").c_str());
        return;
    }

    if (ActiveWorld->AnimationSequences.size() > 1)
    {
        const int32 ActiveIdx = std::clamp(
            ActiveWorld->ActiveSequenceIndex,
            0,
            static_cast<int32>(ActiveWorld->AnimationSequences.size()) - 1);
        const FString SeqName = ActiveWorld->AnimationSequences[ActiveIdx].Name;
        const size_t QuickCount = std::min<size_t>(4, ActiveWorld->AnimationSequences.size());
        FString Title = Prefix + " | 曲目: " + SeqName + " | F1~F" + std::to_string(QuickCount) +
                        ":切曲 | 空格:播放/暂停 | ESC:菜单";
        SDL_SetWindowTitle(Window, Title.c_str());
        return;
    }

    // Detect if scene has a skeletal character with multiple states or clips
    FSceneNode* SkelNode = nullptr;
    TArray<FString> Labels;
    for (const auto& N : ActiveWorld->Nodes)
    {
        if (!N || N->Type != ESceneNodeType::SkeletalMesh) continue;
        if (N->SkelStateMachine.States.size() >= 2)
        {
            SkelNode = N.get();
            for (const auto& S : N->SkelStateMachine.States)
            {
                if (Labels.size() >= 3) break;
                Labels.push_back(S.Name);
            }
            break;
        }
        if (N->SkelMesh && N->SkelMesh->RenderData.Skeleton.Clips.size() >= 2)
        {
            SkelNode = N.get();
            for (const auto& A : N->SkelMesh->RenderData.Skeleton.Clips)
            {
                if (Labels.size() >= 3) break;
                Labels.push_back(A.Name);
            }
            break;
        }
    }

    if (SkelNode && !Labels.empty())
    {
        FString Hint;
        for (size_t i = 0; i < Labels.size(); ++i)
        {
            if (i > 0) Hint += " ";
            Hint += "F" + std::to_string(i + 1) + ":" + Labels[i];
        }
        const char* ModeName = (SkelNode->SkelAnimMode == ESkeletalAnimMode::Sequencer) ? "序列" :
                               (SkelNode->SkelAnimMode == ESkeletalAnimMode::StateMachine) ? "状态机" : "单片段";
        FString Title = Prefix + " [" + ModeName + "] | " + Hint + " | F4:切换模式 | ESC:菜单";
        SDL_SetWindowTitle(Window, Title.c_str());
        return;
    }

    if (!ActiveWorld->AnimationSequence.Tracks.empty())
    {
        SDL_SetWindowTitle(Window, (Prefix + " | 右键+WASD漫游 | 空格:序列 | ESC:菜单").c_str());
    }
    else
    {
        SDL_SetWindowTitle(Window, (Prefix + " | 右键+WASD漫游 | ESC:菜单").c_str());
    }
}

bool UGameEngine::HandleEvent(const SDL_Event& Ev)
{
    if (GameMode)
    {
        FGameModeContext Ctx = BuildGameModeContext();
        if (GameMode->OnEvent(Ctx, Ev))
        {
            if (!GameMode->WantsDefaultSceneControls() && bLookingWithMouse)
            {
                bLookingWithMouse = false;
                SDL_SetRelativeMouseMode(SDL_FALSE);
            }
            return true;
        }
    }
    if (UEngine::HandleEvent(Ev)) return true;
    if (GameMode && !GameMode->WantsDefaultSceneControls()) return false;

    if (Ev.type == SDL_KEYDOWN)
    {
        if (Ev.key.keysym.sym == SDLK_1)
        {
            Pipeline.GetGraphAsset().SetStageImpl("Visibility", "ForwardVisibilityPass");
            Pipeline.GetGraphAsset().SetStageImpl("DeferredLighting", "StandardDeferredLightingPass");
            UNICORN_LOG(LogTemp, Display, "已切换管线组合 1 -> Forward + Standard");
        }
        else if (Ev.key.keysym.sym == SDLK_2)
        {
            Pipeline.GetGraphAsset().SetStageImpl("Visibility", "ForwardVisibilityPass");
            Pipeline.GetGraphAsset().SetStageImpl("DeferredLighting", "ClusteredDeferredLightingPass");
            UNICORN_LOG(LogTemp, Display, "已切换管线组合 2 -> Forward + Clustered (16x9x24)");
        }
        else if (Ev.key.keysym.sym == SDLK_3)
        {
            Pipeline.GetGraphAsset().SetStageImpl("Visibility", "GPUDrivenVisibilityPass");
            Pipeline.GetGraphAsset().SetStageImpl("DeferredLighting", "StandardDeferredLightingPass");
            UNICORN_LOG(LogTemp, Display, "已切换管线组合 3 -> GPU-Driven + Standard");
        }
        else if (Ev.key.keysym.sym == SDLK_4)
        {
            Pipeline.GetGraphAsset().SetStageImpl("Visibility", "GPUDrivenVisibilityPass");
            Pipeline.GetGraphAsset().SetStageImpl("DeferredLighting", "ClusteredDeferredLightingPass");
            UNICORN_LOG(LogTemp, Display, "已切换管线组合 4 -> GPU-Driven + Clustered (默认)");
        }
        else if (Ev.key.keysym.sym == SDLK_5)
        {
            Pipeline.GetGraphAsset().SetStageImpl("GlobalIllumination", "NullRenderPass");
            UNICORN_LOG(LogTemp, Display, "已切换全局光照 -> 关闭 (Off)");
        }
        else if (Ev.key.keysym.sym == SDLK_6)
        {
            Pipeline.GetGraphAsset().SetStageImpl("GlobalIllumination", "SSGIPass");
            UNICORN_LOG(LogTemp, Display, "已切换全局光照 -> SSGI+SVGF");
        }
        else if (Ev.key.keysym.sym == SDLK_7)
        {
            Pipeline.GetGraphAsset().SetStageImpl("GlobalIllumination", "DDGIPass");
            UNICORN_LOG(LogTemp, Display, "已切换全局光照 -> DDGI Probe Volume");
        }
        else if (Ev.key.keysym.sym == SDLK_8)
        {
            Pipeline.GetGraphAsset().SetStageImpl("GlobalIllumination", "HybridGIPass");
            UNICORN_LOG(LogTemp, Display, "已切换全局光照 -> Hybrid (SSGI+DDGI 默认)");
        }
        else if (Ev.key.keysym.sym == SDLK_9)
        {
            Pipeline.GetGraphAsset().SetStageImpl("GlobalIllumination", "ReSTIRGIPass");
            UNICORN_LOG(LogTemp, Display, "已切换全局光照 -> Screen-Space ReSTIR GI");
        }
        else if (Ev.key.keysym.sym == SDLK_l && ActiveWorld)
        {
            ActiveWorld->bEnablePointLights = !ActiveWorld->bEnablePointLights;
            UNICORN_LOG(LogTemp, Display, "动态点光源已%s", ActiveWorld->bEnablePointLights ? "开启" : "关闭");
        }
        else if (ActiveWorld && Ev.key.repeat == 0 &&
                 (Ev.key.keysym.sym == SDLK_SPACE ||
                  Ev.key.keysym.sym == SDLK_F1 || Ev.key.keysym.sym == SDLK_F2 ||
                  Ev.key.keysym.sym == SDLK_F3 || Ev.key.keysym.sym == SDLK_F4))
        {
            if (Ev.key.keysym.sym == SDLK_SPACE)
            {
                if (!ActiveWorld->AnimationSequences.empty() || !ActiveWorld->AnimationSequence.Tracks.empty())
                {
                    ActiveWorld->AnimationSequence.bPlaying = !ActiveWorld->AnimationSequence.bPlaying;
                    SyncSceneBGMWithSequence(ActiveWorld.get(), /*bUserScrubbed=*/false);
                    UNICORN_LOG(LogTemp, Display, "动画序列已%s", ActiveWorld->AnimationSequence.bPlaying ? "播放" : "暂停");
                }
            }
            else
            {
                const int32 FIdx = (Ev.key.keysym.sym == SDLK_F1) ? 0
                                 : (Ev.key.keysym.sym == SDLK_F2) ? 1
                                 : (Ev.key.keysym.sym == SDLK_F3) ? 2 : 3;
                if (ActiveWorld->AnimationSequences.size() > 1)
                {
                    if (FIdx < static_cast<int32>(ActiveWorld->AnimationSequences.size()))
                    {
                        ActiveWorld->SetActiveAnimationSequence(FIdx, true);
                        ActiveWorld->AnimationSequence.bPlaying = true;
                        SyncSceneBGMWithSequence(ActiveWorld.get(), /*bUserScrubbed=*/true);
                        UpdateSceneDrivenWindowTitle();
                        UNICORN_LOG(LogTemp, Display, "已切换场景动画序列 [%d] -> %s",
                            FIdx, ActiveWorld->AnimationSequences[FIdx].Name.c_str());
                    }
                }
                else
                {
                    // Check if scene has a skeletal node with multiple states or clips
                    bool bHasMultiStateSkel = false;
                    for (const auto& N : ActiveWorld->Nodes)
                    {
                        if (!N || N->Type != ESceneNodeType::SkeletalMesh) continue;
                        const bool bMulti = (N->SkelStateMachine.States.size() >= 2) ||
                                            (N->SkelMesh && N->SkelMesh->RenderData.Skeleton.Clips.size() >= 2);
                        if (!bMulti) continue;
                        bHasMultiStateSkel = true;

                        if (FIdx == 3)
                        {
                            if (N->SkelAnimMode == ESkeletalAnimMode::StateMachine)
                            {
                                N->SkelAnimMode = ESkeletalAnimMode::Sequencer;
                                ActiveWorld->AnimationSequence.bPlaying = true;
                            }
                            else
                            {
                                N->SkelAnimMode = ESkeletalAnimMode::StateMachine;
                                if (N->SkelStateMachine.States.empty() && N->SkelMesh && N->SkelMesh->HasSkeleton())
                                {
                                    N->SkelStateMachine = FAnimStateMachine::CreateDefaultForSkeleton(N->SkelMesh->RenderData.Skeleton);
                                }
                            }
                        }
                        else
                        {
                            if (N->SkelStateMachine.States.empty() && N->SkelMesh && N->SkelMesh->HasSkeleton())
                            {
                                N->SkelStateMachine = FAnimStateMachine::CreateDefaultForSkeleton(N->SkelMesh->RenderData.Skeleton);
                            }
                            if (FIdx < static_cast<int32>(N->SkelStateMachine.States.size()))
                            {
                                N->SkelAnimMode = ESkeletalAnimMode::StateMachine;
                                bool bHasSpeedParam = false;
                                for (const auto& P : N->SkelStateMachine.FloatParams)
                                {
                                    if (P.Name == "Speed") { bHasSpeedParam = true; break; }
                                }
                                if (bHasSpeedParam)
                                {
                                    static const float SpeedPresets[3] = { 0.0f, 120.0f, 300.0f };
                                    N->SkelStateMachine.SetFloatParam("Speed", SpeedPresets[FIdx]);
                                }
                                else
                                {
                                    N->SkelStateMachine.ForceTransitionTo(FIdx);
                                }
                            }
                            else if (N->SkelMesh && FIdx < static_cast<int32>(N->SkelMesh->RenderData.Skeleton.Clips.size()))
                            {
                                N->SkelAnimMode = ESkeletalAnimMode::SingleClip;
                                N->SkelClipIndex = static_cast<uint32>(FIdx);
                            }
                        }
                    }
                    if (bHasMultiStateSkel)
                    {
                        UpdateSceneDrivenWindowTitle();
                    }
                }
            }
        }
    }
    else if (Ev.type == SDL_MOUSEBUTTONDOWN && Ev.button.button == SDL_BUTTON_RIGHT)
    {
        bLookingWithMouse = true;
        SDL_SetRelativeMouseMode(SDL_TRUE);
    }
    else if (Ev.type == SDL_MOUSEBUTTONUP && Ev.button.button == SDL_BUTTON_RIGHT)
    {
        bLookingWithMouse = false;
        SDL_SetRelativeMouseMode(SDL_FALSE);
    }
    else if (Ev.type == SDL_MOUSEMOTION && bLookingWithMouse && ActiveWorld)
    {
        constexpr float Sensitivity = 0.14f;
        ActiveWorld->Camera.YawDeg += static_cast<float>(Ev.motion.xrel) * Sensitivity;
        ActiveWorld->Camera.PitchDeg = std::clamp(ActiveWorld->Camera.PitchDeg - static_cast<float>(Ev.motion.yrel) * Sensitivity, -85.0f, 85.0f);
        ActiveWorld->SyncCameraToNode();
    }
    else if (Ev.type == SDL_MOUSEWHEEL && ActiveWorld)
    {
        const float WheelDelta = (Ev.wheel.direction == SDL_MOUSEWHEEL_FLIPPED)
            ? -static_cast<float>(Ev.wheel.y)
            : static_cast<float>(Ev.wheel.y);
        ActiveWorld->Camera.AdjustMoveSpeedByWheel(WheelDelta);
    }
    // M18-4 Android dual-zone touch input (left screen: move, right screen: camera look)
    else if (Ev.type == SDL_FINGERMOTION && ActiveWorld)
    {
        const float MoveSpeed = ActiveWorld->Camera.MoveSpeed;
        if (Ev.tfinger.x < 0.5f)
        {
            const float YawRad = ActiveWorld->Camera.YawDeg * (3.14159265f / 180.0f);
            const float PitchRad = ActiveWorld->Camera.PitchDeg * (3.14159265f / 180.0f);
            const FVector Forward(
                std::cos(PitchRad) * std::cos(YawRad),
                std::cos(PitchRad) * std::sin(YawRad),
                std::sin(PitchRad));
            const FVector Right = FVector::CrossProduct(FVector(0.0f, 0.0f, 1.0f), Forward).GetSafeNormal();
            ActiveWorld->Camera.Position = ActiveWorld->Camera.Position
                + (Forward * (-Ev.tfinger.dy * 10.0f) + Right * (Ev.tfinger.dx * 10.0f)) * MoveSpeed * 0.08f;
            ActiveWorld->SyncCameraToNode();
        }
        else
        {
            constexpr float TouchLookSens = 140.0f;
            ActiveWorld->Camera.YawDeg += Ev.tfinger.dx * TouchLookSens;
            ActiveWorld->Camera.PitchDeg = std::clamp(ActiveWorld->Camera.PitchDeg - Ev.tfinger.dy * TouchLookSens, -85.0f, 85.0f);
            ActiveWorld->SyncCameraToNode();
        }
        return true;
    }
    return false;
}

EPixelFormat UGameEngine::GetPipelineOutputFormat() const
{
    if (!InitParams.DumpFramePath.empty())
    {
        return EPixelFormat::R8G8B8A8_SRGB;
    }
    return UEngine::GetPipelineOutputFormat();
}

bool UGameEngine::OnPostInitialize()
{
    if (!InitParams.DumpFramePath.empty())
    {
        const FIntPoint VPSize = VulkanRHI.GetViewport()->GetSize();
        FRHITextureDesc D;
        D.Width = static_cast<uint32>(std::max(1, VPSize.X));
        D.Height = static_cast<uint32>(std::max(1, VPSize.Y));
        D.Depth = 1;
        D.MipLevels = 1;
        D.Format = EPixelFormat::R8G8B8A8_SRGB;
        D.Usage = ETextureUsageFlags::RenderTarget | ETextureUsageFlags::Sampled | ETextureUsageFlags::TransferSrc;
        D.DebugName = "Game_DumpFrameTarget";
        DumpTarget = VulkanRHI.CreateTexture2D(D);
        bDumpTargetInitialized = false;
        if (!DumpTarget) return false;
    }
    if (GameMode)
    {
        FGameModeContext Ctx = BuildGameModeContext();
        if (!GameMode->OnInitialize(Ctx))
        {
            return false;
        }
        if (GameMode->WantsDefaultSceneControls())
        {
            UpdateSceneDrivenWindowTitle();
        }
    }
    else
    {
        UpdateSceneDrivenWindowTitle();
    }
    return true;
}

void UGameEngine::OnPreShutdown()
{
    if (GameMode)
    {
        FGameModeContext Ctx = BuildGameModeContext();
        GameMode->OnShutdown(Ctx);
        GameMode.reset();
    }
    DumpTarget.reset();
    bDumpTargetInitialized = false;
}

void UGameEngine::TickAndRenderFrame(float DeltaSec, float TimeSec, uint64 FrameIndex)
{
    if (!ActiveWorld) return;
    if (GameMode)
    {
        FGameModeContext Ctx = BuildGameModeContext();
        GameMode->OnTick(Ctx, DeltaSec, TimeSec, FrameIndex);
        if (GameMode->WantsQuit())
        {
            bRunning = false;
            return;
        }
        if (!GameMode->WantsDefaultSceneControls() && bLookingWithMouse)
        {
            bLookingWithMouse = false;
            SDL_SetRelativeMouseMode(SDL_FALSE);
        }
    }
    if (!GameMode || GameMode->WantsDefaultSceneControls())
    {
        if (InitParams.bCameraSweep)
        {
            ActiveWorld->Camera.Position.X = ActiveWorld->DefaultCamera.Position.X + std::sin(TimeSec * 1.6f) * 140.0f;
            ActiveWorld->Camera.Position.Y = ActiveWorld->DefaultCamera.Position.Y + std::sin(TimeSec * 0.9f) * 260.0f;
            ActiveWorld->Camera.YawDeg = ActiveWorld->DefaultCamera.YawDeg + std::sin(TimeSec * 1.3f) * 28.0f;
            ActiveWorld->Camera.PitchDeg = ActiveWorld->DefaultCamera.PitchDeg + std::sin(TimeSec * 1.1f) * 10.0f;
        }
        UpdateCameraInput(*ActiveWorld, DeltaSec, true);
    }
    ActiveWorld->SyncCameraToNode();
    ActiveWorld->Tick(DeltaSec, TimeSec);

    if (InitParams.bStressHotSwitch && FrameIndex > 0 && (FrameIndex % 25ull) == 0ull)
    {
        const uint64 Step = FrameIndex / 25ull;
        const ERenderPipelineMode TargetMode = ((Step % 3ull) == 1ull)
            ? ERenderPipelineMode::RayTracing
            : ERenderPipelineMode::Rasterization;
        Pipeline.GetGraphAsset().SetPipelineMode(TargetMode);
        static const char* VisModes[] = { "GPUDrivenVisibilityPass", "ForwardVisibilityPass" };
        static const char* LightModes[] = { "ClusteredDeferredLightingPass", "StandardDeferredLightingPass" };
        static const char* GIModes[] = { "ReSTIRGIPass", "HybridGIPass", "SSGIPass", "DDGIPass", "NullRenderPass" };
        static const char* DenoiseModes[] = { "SVGFDenoiserPass", "ReLAXDenoiserPass", "BilateralDenoiserPass" };
        Pipeline.GetGraphAsset().SetStageImpl("Visibility", VisModes[Step % 2]);
        Pipeline.GetGraphAsset().SetStageImpl("DeferredLighting", LightModes[(Step / 2) % 2]);
        Pipeline.GetGraphAsset().SetStageImpl("GlobalIllumination", GIModes[Step % 5]);
        Pipeline.GetGraphAsset().SetStageImpl("GIDenoiser", DenoiseModes[Step % 3]);
        Pipeline.GetGraphAsset().SetStageImpl("SpecularReflection", (Step % 2 == 0) ? "SpecularReflectionPass" : "NullRenderPass");
        Pipeline.GetGraphAsset().SetStageImpl("AccumulationDoF", (Step % 2 == 0) ? "AccumulationDoFPass" : "NullRenderPass");
        Pipeline.GetGraphAsset().SetStageImpl("EyeAdaptation", (Step % 2 == 0) ? "AutoExposurePass" : "NullRenderPass");
        Pipeline.GetGraphAsset().SetStageImpl("SPDBloom", (Step % 2 == 0) ? "SPDBloomPass" : "NullRenderPass");
        Pipeline.ResetHistoryResources();
    }

    const bool bUseOffscreenDump = !InitParams.DumpFramePath.empty() && (DumpTarget != nullptr);
    const FIntPoint VPSize = bUseOffscreenDump
        ? FIntPoint(static_cast<int32>(DumpTarget->GetDesc().Width), static_cast<int32>(DumpTarget->GetDesc().Height))
        : VulkanRHI.GetViewport()->GetSize();
    const ERenderPipelineMode FramePipelineMode = Pipeline.GetGraphAsset().GetPipelineMode();
    TMap<FString, FString> FrameStageImpls = Pipeline.GetGraphAsset().SnapshotStageImpls();
    const auto TAAIt = FrameStageImpls.find("TemporalAA");
    const bool bEnableJitter = (FramePipelineMode == ERenderPipelineMode::Rasterization) &&
                               (TAAIt == FrameStageImpls.end() || TAAIt->second.empty() ||
                                TAAIt->second == "TAAPass" || TAAIt->second == "DLSSPass" ||
                                TAAIt->second == "TSRPass" || TAAIt->second == "DLRRDenoiserPass");
    const FSceneView View = ActiveWorld->BuildSceneView(VPSize, TimeSec, bEnableJitter);
    FScene FrameScene = ActiveWorld->Scene.CaptureRenderSnapshot(ActiveWorld->bEnablePointLights);
    FrameScene.SceneBounds = ActiveWorld->SceneBounds;

    TSharedPtr<const void> UiSnapshot;
    if (GameMode)
    {
        FGameModeContext Ctx = BuildGameModeContext();
        UiSnapshot = GameMode->OnPrepareUI(Ctx, View.ViewProjMatrixUnjittered, VPSize);
    }

    const FRHITextureRef FrameDumpTarget = DumpTarget;
    const ERHIAccess PrevDumpAccess = bDumpTargetInitialized ? ERHIAccess::SRVGraphics : ERHIAccess::Unknown;
    if (bUseOffscreenDump)
    {
        bDumpTargetInitialized = true;
    }
    IGameMode* RawGameMode = GameMode.get();

    ENQUEUE_RENDER_COMMAND(RenderGameFrame)(
        [this, FrameScene = std::move(FrameScene), FrameStageImpls = std::move(FrameStageImpls), FramePipelineMode, View, FrameIndex, bUseOffscreenDump, FrameDumpTarget, PrevDumpAccess, RawGameMode, VPSize, UiSnapshot = std::move(UiSnapshot)](FRHICommandListImmediate& RHICmdList)
    {
        const uint32 PoolSlot = static_cast<uint32>(FrameIndex % GMaxFramesInFlight);
        auto& TexPool = TransientPools[PoolSlot];
        auto& BufPool = TransientBufferPools[PoolSlot];
        FRDGBuilder Builder(&TexPool, /*bEnableTimestamps=*/true, &BufPool);
        FRDGTextureHandle TargetHandle;
        if (bUseOffscreenDump)
        {
            TargetHandle = Builder.RegisterExternalTexture("Game_DumpFrameTarget", FrameDumpTarget, PrevDumpAccess);
            Builder.QueueTextureExtraction(TargetHandle, ERHIAccess::SRVGraphics);
        }
        else
        {
            auto BackBuffer = VulkanRHI.GetViewport()->GetCurrentBackBuffer();
            TargetHandle = Builder.RegisterExternalTexture("BackBuffer", BackBuffer, ERHIAccess::SwapchainAcquire);
            Builder.QueueTextureExtraction(TargetHandle, ERHIAccess::Present);
        }

        Pipeline.BuildFrame(Builder, FrameScene, GPUScene, View, TargetHandle, EPinInspectMode::RawPassthrough, InitParams.InspectPinOverride, FrameIndex, &FrameStageImpls, FramePipelineMode, /*bUseAssetMode=*/false);
        if (RawGameMode)
        {
            RawGameMode->OnEnqueueUIPass(Builder, TargetHandle, VPSize, UiSnapshot);
        }

        Builder.Compile();
        Pipeline.SetLatestCompiledGraph(Builder.CaptureCompiledGraph(FrameIndex));
        RHICmdList.BeginFrame(FrameIndex);
        TexPool.BeginFrame(FrameIndex);
        BufPool.BeginFrame(FrameIndex);
        Builder.Execute(RHICmdList);
        TexPool.SweepExpired(120);
        BufPool.SweepExpired(120);
        LastCulledPasses = Builder.GetCulledPassCount();
        LastExecutedPasses = Builder.GetExecutedPassCount();
        LastAliasedSavedBytes = Builder.GetAliasedSavedBytes();

        VulkanRHI.SubmitCommandPacket(RHICmdList.ExtractPacket(), /*bPresent=*/!bUseOffscreenDump);
    });

    FrameEndSync.Sync();
}
