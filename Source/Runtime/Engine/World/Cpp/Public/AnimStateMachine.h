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
    LessEqual    = 3
};

inline const char* AnimCompareOpToString(EAnimCompareOp Op)
{
    switch (Op)
    {
    case EAnimCompareOp::Greater:      return "Greater";
    case EAnimCompareOp::GreaterEqual: return "GreaterEqual";
    case EAnimCompareOp::Less:         return "Less";
    case EAnimCompareOp::LessEqual:    return "LessEqual";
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
    default:                           return ">";
    }
}

inline EAnimCompareOp AnimCompareOpFromString(const FString& Str)
{
    if (Str == "GreaterEqual" || Str == ">=") return EAnimCompareOp::GreaterEqual;
    if (Str == "Less"         || Str == "<")  return EAnimCompareOp::Less;
    if (Str == "LessEqual"    || Str == "<=") return EAnimCompareOp::LessEqual;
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

class FAnimStateMachine
{
public:
    TArray<FAnimStateNode> States;
    TArray<FAnimStateTransition> Transitions;
    TArray<FAnimFloatParam> FloatParams;
    int32 EntryState = 0;

    // Runtime state (not serialized)
    int32 CurrentState = 0;
    int32 PrevState = -1;
    float StateTime = 0.0f;
    float PrevStateTime = 0.0f;
    float BlendElapsed = 0.0f;
    float BlendDuration = 0.0f;

    static FAnimStateMachine CreateDefaultForSkeleton(const FSkeletonData& Skel);

    void ResetRuntime();
    void SetFloatParam(const FString& Name, float Value);
    float GetFloatParam(const FString& Name, float DefaultVal = 0.0f) const;
    bool ForceTransitionTo(int32 TargetState, float InBlendDuration = 0.35f);

    bool IsBlending() const;
    float GetBlendAlpha() const; // Smoothstepped [0, 1]
    const char* GetCurrentStateName() const;
    const char* GetPrevStateName() const;

    void Tick(float DeltaSec, FSkeletalPoseEval& OutEval);
};
