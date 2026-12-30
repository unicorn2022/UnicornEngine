#include "TacticalOrbitCamera.h"

#include <algorithm>
#include <cmath>

namespace
{
    float ExpLerpAlpha(float Lambda, float Dt)
    {
        return 1.0f - std::exp(-std::max(0.0f, Lambda) * std::max(0.0f, Dt));
    }

    float LerpAngleDeg(float A, float B, float T)
    {
        float Diff = std::fmod(B - A, 360.0f);
        if (Diff > 180.0f) Diff -= 360.0f;
        if (Diff < -180.0f) Diff += 360.0f;
        return A + Diff * T;
    }
}

void FTacticalOrbitCameraController::Reset()
{
    TargetTier = 0;
    TargetPivot = { 0.0f, 0.0f, TierHeightsCm[0] + 100.0f };
    CurrentPivot = TargetPivot;
    TargetYawDeg = -45.0f;
    TargetPitchDeg = -28.0f;
    CurrentYawDeg = TargetYawDeg;
    CurrentPitchDeg = TargetPitchDeg;
    TargetDistanceCm = 1150.0f;
    CurrentDistanceCm = TargetDistanceCm;
    ActiveCloseupSeq = nullptr;
    CloseupWeight = 0.0f;
    CloseupTimeSec = 0.0f;
    bCloseupStopping = false;
    ShakeAmplitudeCm = 0.0f;
    ShakeDurationSec = 0.0f;
    ShakeElapsedSec = 0.0f;
    HitStopRemainingSec = 0.0f;
}

void FTacticalOrbitCameraController::SetTargetTier(uint32 TierIndex)
{
    TargetTier = std::min<uint32>(TierIndex, 3u);
    TargetPivot.Z = TierHeightsCm[TargetTier] + 100.0f;
}

void FTacticalOrbitCameraController::SetPresetOrbit(float YawDeg, float PitchDeg, float DistanceCm, const FVector& Pivot, bool bImmediate)
{
    TargetYawDeg = YawDeg;
    TargetPitchDeg = std::clamp(PitchDeg, -76.0f, -4.0f);
    TargetDistanceCm = std::clamp(DistanceCm, 420.0f, 4600.0f);
    TargetPivot = Pivot;
    if (bImmediate)
    {
        CurrentYawDeg = TargetYawDeg;
        CurrentPitchDeg = TargetPitchDeg;
        CurrentDistanceCm = TargetDistanceCm;
        CurrentPivot = TargetPivot;
    }
}

void FTacticalOrbitCameraController::SetAutoFraming(float DistanceCm, float PivotZ, bool bImmediate)
{
    TargetDistanceCm = std::clamp(DistanceCm, 420.0f, 4600.0f);
    TargetPivot.Z = PivotZ;
    if (bImmediate)
    {
        CurrentDistanceCm = TargetDistanceCm;
        CurrentPivot.Z = TargetPivot.Z;
    }
}

void FTacticalOrbitCameraController::SetFocusActors(TSpan<const FVector> ActorWorldPositions)
{
    if (ActorWorldPositions.empty()) return;
    FVector MinP = ActorWorldPositions[0];
    FVector MaxP = ActorWorldPositions[0];
    for (const auto& P : ActorWorldPositions)
    {
        MinP.X = std::min(MinP.X, P.X); MinP.Y = std::min(MinP.Y, P.Y); MinP.Z = std::min(MinP.Z, P.Z);
        MaxP.X = std::max(MaxP.X, P.X); MaxP.Y = std::max(MaxP.Y, P.Y); MaxP.Z = std::max(MaxP.Z, P.Z);
    }
    TargetPivot = (MinP + MaxP) * 0.5f;
    TargetPivot.Z += 80.0f;
    const float Span = (MaxP - MinP).Size();
    TargetDistanceCm = std::clamp(Span * 1.15f + 520.0f, 550.0f, 2800.0f);
}

void FTacticalOrbitCameraController::ApplyOrbitDrag(float DeltaX, float DeltaY)
{
    TargetYawDeg += DeltaX * 0.28f;
    TargetPitchDeg = std::clamp(TargetPitchDeg - DeltaY * 0.24f, -76.0f, -4.0f);
}

void FTacticalOrbitCameraController::ApplyZoom(float WheelDelta)
{
    if (std::abs(WheelDelta) < 1e-4f) return;
    TargetDistanceCm = std::clamp(TargetDistanceCm * std::pow(0.88f, WheelDelta), 420.0f, 4600.0f);
}

void FTacticalOrbitCameraController::TriggerSequenceCloseup(const FAnimationSequence* Seq, float BlendInSec, float BlendOutSec)
{
    ActiveCloseupSeq = Seq;
    CloseupTimeSec = 0.0f;
    CloseupBlendInSec = std::max(0.01f, BlendInSec);
    CloseupBlendOutSec = std::max(0.01f, BlendOutSec);
    bCloseupStopping = false;
}

void FTacticalOrbitCameraController::StopSequenceCloseup()
{
    bCloseupStopping = true;
}

void FTacticalOrbitCameraController::TriggerShake(float AmplitudeCm, float DurationSec)
{
    ShakeAmplitudeCm = std::max(ShakeAmplitudeCm, std::max(0.0f, AmplitudeCm));
    ShakeDurationSec = std::max(0.05f, DurationSec);
    ShakeElapsedSec = 0.0f;
}

void FTacticalOrbitCameraController::TriggerHitStop(float DurationSec)
{
    HitStopRemainingSec = std::max(HitStopRemainingSec, std::clamp(DurationSec, 0.0f, 0.25f));
}

float FTacticalOrbitCameraController::Update(float RealDeltaSec, const FInputActionMap* Input, FCameraState& OutCamera)
{
    const float Dt = std::max(0.0f, RealDeltaSec);

    if (Input)
    {
        if (Input->WasActionPressed(EInputAction::FocusTier1)) SetTargetTier(0);
        if (Input->WasActionPressed(EInputAction::FocusTier2)) SetTargetTier(1);
        if (Input->WasActionPressed(EInputAction::FocusTier3)) SetTargetTier(2);
        if (Input->WasActionPressed(EInputAction::FocusTier4)) SetTargetTier(3);
        if (Input->WasActionPressed(EInputAction::ResetCamera)) Reset();
    }

    float EffectiveSimDt = Dt;
    if (HitStopRemainingSec > 0.0f)
    {
        HitStopRemainingSec = std::max(0.0f, HitStopRemainingSec - Dt);
        EffectiveSimDt = 0.0f;
    }

    const float Alpha = ExpLerpAlpha(8.5f, Dt);
    CurrentPivot.X += (TargetPivot.X - CurrentPivot.X) * Alpha;
    CurrentPivot.Y += (TargetPivot.Y - CurrentPivot.Y) * Alpha;
    CurrentPivot.Z += (TargetPivot.Z - CurrentPivot.Z) * Alpha;
    CurrentYawDeg = LerpAngleDeg(CurrentYawDeg, TargetYawDeg, Alpha);
    CurrentPitchDeg += (TargetPitchDeg - CurrentPitchDeg) * Alpha;
    CurrentDistanceCm += (TargetDistanceCm - CurrentDistanceCm) * Alpha;

    const float YawRad = DegreesToRadians(CurrentYawDeg);
    const float PitchRad = DegreesToRadians(CurrentPitchDeg);
    const FVector Forward(
        std::cos(PitchRad) * std::cos(YawRad),
        std::cos(PitchRad) * std::sin(YawRad),
        std::sin(PitchRad));

    FVector CamPos = CurrentPivot - Forward * CurrentDistanceCm;
    float CamYaw = CurrentYawDeg;
    float CamPitch = CurrentPitchDeg;
    float CamFov = BaseFovDeg;

    if (ActiveCloseupSeq)
    {
        CloseupTimeSec += Dt;
        const float SeqDur = std::max(0.05f, ActiveCloseupSeq->Duration);
        if (CloseupTimeSec >= SeqDur) bCloseupStopping = true;

        if (!bCloseupStopping)
        {
            CloseupWeight = std::min(1.0f, CloseupWeight + Dt / CloseupBlendInSec);
        }
        else
        {
            CloseupWeight = std::max(0.0f, CloseupWeight - Dt / CloseupBlendOutSec);
        }

        const float SmoothW = CloseupWeight * CloseupWeight * (3.0f - 2.0f * CloseupWeight);
        FCameraState SeqCam;
        SeqCam.Position = CamPos;
        SeqCam.YawDeg = CamYaw;
        SeqCam.PitchDeg = CamPitch;
        SeqCam.FovDeg = CamFov;
        const float EvalT = std::min(CloseupTimeSec, SeqDur);
        const FTransformTrack* CamTrack = nullptr;
        for (const auto& Tr : ActiveCloseupSeq->Tracks)
        {
            if (Tr.bEnabled && !Tr.Keyframes.empty())
            {
                if (Tr.CachedNodeName.find("Camera") != FString::npos ||
                    Tr.CachedNodeName.find("摄像机") != FString::npos)
                {
                    CamTrack = &Tr;
                    break;
                }
                if (!CamTrack) CamTrack = &Tr;
            }
        }
        if (CamTrack)
        {
            const FTransformComponent T = CamTrack->Evaluate(EvalT);
            CamPos = CamPos + (T.Position - CamPos) * SmoothW;
            CamYaw = LerpAngleDeg(CamYaw, T.Rotation.Yaw, SmoothW);
            CamPitch = CamPitch + (T.Rotation.Pitch - CamPitch) * SmoothW;
        }
        if (bCloseupStopping && CloseupWeight <= 0.001f)
        {
            ActiveCloseupSeq = nullptr;
            CloseupWeight = 0.0f;
            bCloseupStopping = false;
        }
    }

    // Damped high-frequency camera shake (keeps working during Hit-Stop for crisp impact feel)
    if (ShakeDurationSec > 0.0f && ShakeElapsedSec < ShakeDurationSec)
    {
        ShakeElapsedSec += Dt;
        const float T = std::clamp(ShakeElapsedSec / ShakeDurationSec, 0.0f, 1.0f);
        const float Decay = (1.0f - T) * (1.0f - T);
        const float Freq = 52.0f;
        const float Sx = std::sin(ShakeElapsedSec * Freq) * ShakeAmplitudeCm * Decay;
        const float Sy = std::cos(ShakeElapsedSec * Freq * 1.37f) * ShakeAmplitudeCm * Decay;
        const float Sz = std::sin(ShakeElapsedSec * Freq * 2.11f) * ShakeAmplitudeCm * 0.5f * Decay;
        CamPos = CamPos + FVector(Sx, Sy, Sz);
        if (ShakeElapsedSec >= ShakeDurationSec)
        {
            ShakeAmplitudeCm = 0.0f;
            ShakeDurationSec = 0.0f;
        }
    }

    OutCamera.Position = CamPos;
    OutCamera.YawDeg = CamYaw;
    OutCamera.PitchDeg = CamPitch;
    OutCamera.FovDeg = CamFov;
    return EffectiveSimDt;
}

void FTacticalOrbitCameraController::BuildPickingRay(
    const FCameraState& Cam,
    float AspectRatio,
    float ScreenU,
    float ScreenV,
    FVector& OutOrigin,
    FVector& OutDir)
{
    const float YawRad = DegreesToRadians(Cam.YawDeg);
    const float PitchRad = DegreesToRadians(Cam.PitchDeg);
    const FVector Forward = FVector(
        std::cos(PitchRad) * std::cos(YawRad),
        std::cos(PitchRad) * std::sin(YawRad),
        std::sin(PitchRad)).GetSafeNormal();
    const FVector Right = FVector::CrossProduct(Forward, FVector::UpVector()).GetSafeNormal();
    const FVector Up = FVector::CrossProduct(Right, Forward).GetSafeNormal();

    const float HalfTanY = std::tan(DegreesToRadians(Cam.FovDeg) * 0.5f);
    const float HalfTanX = HalfTanY * std::max(0.1f, AspectRatio);
    const float NdcX = (ScreenU * 2.0f - 1.0f);
    const float NdcY = (1.0f - ScreenV * 2.0f);

    OutOrigin = Cam.Position;
    OutDir = (Forward + Right * (NdcX * HalfTanX) + Up * (NdcY * HalfTanY)).GetSafeNormal();
}
