#pragma once

#include "CoreMinimal.h"
#include "Math/UnicornMath.h"
#include "Scene.h"

struct FSkeletonData;

enum class EAnimCompareOp : uint8
{
    Greater      = 0,
    GreaterEqual = 1,
    Less         = 2,
    LessEqual    = 3,
    BoolTrue     = 4,
    BoolFalse    = 5,
    Trigger      = 6
};

inline const char* AnimCompareOpToString(EAnimCompareOp Op)
{
    switch (Op)
    {
    case EAnimCompareOp::Greater:      return "Greater";
    case EAnimCompareOp::GreaterEqual: return "GreaterEqual";
    case EAnimCompareOp::Less:         return "Less";
    case EAnimCompareOp::LessEqual:    return "LessEqual";
    case EAnimCompareOp::BoolTrue:     return "BoolTrue";
    case EAnimCompareOp::BoolFalse:    return "BoolFalse";
    case EAnimCompareOp::Trigger:      return "Trigger";
    default:                           return "Greater";
    }
}

inline const char* AnimCompareOpSymbol(EAnimCompareOp Op)
{
    switch (Op)
    {
    case EAnimCompareOp::Greater:      return ">";
    case EAnimCompareOp::GreaterEqual: return ">=";
    case EAnimCompareOp::Less:         return "<";
    case EAnimCompareOp::LessEqual:    return "<=";
    case EAnimCompareOp::BoolTrue:     return "==true";
    case EAnimCompareOp::BoolFalse:    return "==false";
    case EAnimCompareOp::Trigger:      return "!";
    default:                           return ">";
    }
}

inline EAnimCompareOp AnimCompareOpFromString(const FString& Str)
{
    if (Str == "GreaterEqual" || Str == ">=")      return EAnimCompareOp::GreaterEqual;
    if (Str == "Less"         || Str == "<")       return EAnimCompareOp::Less;
    if (Str == "LessEqual"    || Str == "<=")      return EAnimCompareOp::LessEqual;
    if (Str == "BoolTrue"     || Str == "==true")  return EAnimCompareOp::BoolTrue;
    if (Str == "BoolFalse"    || Str == "==false") return EAnimCompareOp::BoolFalse;
    if (Str == "Trigger"      || Str == "!")       return EAnimCompareOp::Trigger;
    return EAnimCompareOp::Greater;
}

struct FAnimStateNode
{
    FString Name = "Idle";
    uint32 ClipIndex = 0;
    float PlayRate = 1.0f;
    bool bLoop = true;
    FVector2D EditorPos{ 80.0f, 80.0f };
};

struct FAnimStateTransition
{
    int32 FromState = 0;
    int32 ToState = 1;
    FString ParamName = "Speed";
    EAnimCompareOp Op = EAnimCompareOp::Greater;
    float Threshold = 40.0f;
    float BlendDuration = 0.35f;
};

struct FAnimFloatParam
{
    FString Name = "Speed";
    float Value = 0.0f;
    float MinValue = 0.0f;
    float MaxValue = 400.0f;
};

struct FAnimBoolParam
{
    FString Name;
    bool Value = false;
};

struct FAnimNotifyEvent
{
    uint32 ClipIndex = 0;
    float TimeSec = 0.0f;
    FString NotifyName;
};

struct FAnimMontageState
{
    bool bActive = false;
    uint32 ClipIndex = 0;
    float DurationSec = 1.0f;
    float PlayRate = 1.0f;
    float BlendInSec = 0.15f;
    float BlendOutSec = 0.20f;
    float ElapsedSec = 0.0f;
    float PrevElapsedSec = 0.0f;
    bool bStopping = false;
};

class FAnimStateMachine
{
public:
    TArray<FAnimStateNode> States;
    TArray<FAnimStateTransition> Transitions;
    TArray<FAnimFloatParam> FloatParams;
    TArray<FAnimBoolParam> BoolParams;
    TArray<FAnimNotifyEvent> Notifies;
    int32 EntryState = 0;

    // Runtime state (not serialized)
    int32 CurrentState = 0;
    int32 PrevState = -1;
    float StateTime = 0.0f;
    float PrevStateTime = 0.0f;
    float BlendElapsed = 0.0f;
    float BlendDuration = 0.0f;
    FAnimMontageState ActiveMontage;
    TArray<FString> PendingTriggers;
    TArray<FString> FiredNotifies;

    static FAnimStateMachine CreateDefaultForSkeleton(const FSkeletonData& Skel);

    void ResetRuntime();
    void SetFloatParam(const FString& Name, float Value);
    float GetFloatParam(const FString& Name, float DefaultVal = 0.0f) const;
    void SetBoolParam(const FString& Name, bool bValue);
    bool GetBoolParam(const FString& Name, bool bDefault = false) const;
    void FireTrigger(const FString& Name);
    bool ConsumeTrigger(const FString& Name);
    bool ForceTransitionTo(int32 TargetState, float InBlendDuration = 0.35f);

    // One-shot skill/hit-react montage overlay (M30-1 / GAP-05)
    void PlayMontage(uint32 ClipIndex, float DurationSec, float BlendInSec = 0.12f, float BlendOutSec = 0.18f, float PlayRate = 1.0f);
    void StopMontage();
    bool IsPlayingMontage() const { return ActiveMontage.bActive; }

    void AddNotify(uint32 ClipIndex, float TimeSec, const FString& NotifyName);
    void DrainFiredNotifies(TArray<FString>& OutNotifies);

    bool IsBlending() const;
    float GetBlendAlpha() const; // Smoothstepped [0, 1]
    const char* GetCurrentStateName() const;
    const char* GetPrevStateName() const;

    void Tick(float DeltaSec, FSkeletalPoseEval& OutEval);
};
