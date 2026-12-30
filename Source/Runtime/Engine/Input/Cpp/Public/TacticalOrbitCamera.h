#pragma once

#include "CoreMinimal.h"
#include "Math/UnicornMath.h"
#include "World.h"
#include "InputActionMap.h"

// 4-tier vertical tactical orbital camera controller (M29-1 / GAP-01).
// Supports: 3/4 default framing, smooth tier transitions (Z=0/450/900/1450 cm),
// .useq skill closeup blend-in/blend-out, damped impact shake, and 60~100 ms Hit-Stop.
class FTacticalOrbitCameraController
{
public:
    static constexpr float TierHeightsCm[4] = { 0.0f, 450.0f, 900.0f, 1450.0f };

    void Reset();
    void SetTargetTier(uint32 TierIndex); // 0..3 -> Z=0/450/900/1450 cm
    void SetPresetOrbit(float YawDeg, float PitchDeg, float DistanceCm, const FVector& Pivot, bool bImmediate = false);
    // Smoothly adjusts distance & pivot height without disturbing user-controlled Yaw/Pitch.
    void SetAutoFraming(float DistanceCm, float PivotZ, bool bImmediate = false);
    uint32 GetTargetTier() const { return TargetTier; }

    // Auto-frame alive character positions while preserving orbital yaw/pitch.
    void SetFocusActors(TSpan<const FVector> ActorWorldPositions);

    void ApplyOrbitDrag(float DeltaX, float DeltaY);
    void ApplyZoom(float WheelDelta);

    // Skill closeup driven by FAnimationSequence (.useq) camera track blended over tactical pose.
    void TriggerSequenceCloseup(const FAnimationSequence* Seq, float BlendInSec = 0.25f, float BlendOutSec = 0.35f);
    void StopSequenceCloseup();

    // Damped camera shake & Hit-Stop (60~100 ms typical).
    void TriggerShake(float AmplitudeCm, float DurationSec);
    void TriggerHitStop(float DurationSec = 0.08f);
    bool IsHitStopActive() const { return HitStopRemainingSec > 0.0f; }

    // Returns effective simulation dt (0 during Hit-Stop) and writes camera state.
    float Update(float RealDeltaSec, const FInputActionMap* Input, FCameraState& OutCamera);

    // Screen-space ray helper for 3D picking (normalized screen UV in [0,1]x[0,1]).
    static void BuildPickingRay(
        const FCameraState& Cam,
        float AspectRatio,
        float ScreenU,
        float ScreenV,
        FVector& OutOrigin,
        FVector& OutDir);

private:
    uint32 TargetTier = 0;
    FVector TargetPivot{ 0.0f, 0.0f, TierHeightsCm[0] };
    FVector CurrentPivot{ 0.0f, 0.0f, TierHeightsCm[0] };
    float TargetYawDeg = -45.0f;
    float TargetPitchDeg = -28.0f; // 3/4 slightly elevated tactical look-down
    float CurrentYawDeg = -45.0f;
    float CurrentPitchDeg = -28.0f;
    float TargetDistanceCm = 1150.0f;
    float CurrentDistanceCm = 1150.0f;
    float BaseFovDeg = 46.0f;

    // Optional .useq closeup blend
    const FAnimationSequence* ActiveCloseupSeq = nullptr;
    float CloseupTimeSec = 0.0f;
    float CloseupBlendInSec = 0.25f;
    float CloseupBlendOutSec = 0.35f;
    float CloseupWeight = 0.0f;
    bool bCloseupStopping = false;

    // Shake & Hit-Stop
    float ShakeAmplitudeCm = 0.0f;
    float ShakeDurationSec = 0.0f;
    float ShakeElapsedSec = 0.0f;
    float HitStopRemainingSec = 0.0f;
};
