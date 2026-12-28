#include "AnimStateMachine.h"
#include "SkeletonAsset.h"
#include <algorithm>
#include <cmath>

namespace
{
    bool EvaluateCondition(float Value, EAnimCompareOp Op, float Threshold)
    {
        switch (Op)
        {
        case EAnimCompareOp::Greater:      return Value > Threshold;
        case EAnimCompareOp::GreaterEqual: return Value >= Threshold;
        case EAnimCompareOp::Less:         return Value < Threshold;
        case EAnimCompareOp::LessEqual:    return Value <= Threshold;
        default:                           return false;
        }
    }

    float SmoothStep01(float T)
    {
        const float C = std::clamp(T, 0.0f, 1.0f);
        return C * C * (3.0f - 2.0f * C);
    }
}

FAnimStateMachine FAnimStateMachine::CreateDefaultForSkeleton(const FSkeletonData& Skel)
{
    FAnimStateMachine SM;
    FAnimFloatParam SpeedParam;
    SpeedParam.Name = "Speed";
    SpeedParam.Value = 0.0f;
    SpeedParam.MinValue = 0.0f;
    SpeedParam.MaxValue = 400.0f;
    SM.FloatParams.push_back(SpeedParam);

    const uint32 ClipCount = Skel.GetClipCount();
    for (uint32 i = 0; i < ClipCount; ++i)
    {
        FAnimStateNode Node;
        Node.Name = Skel.Clips[i].Name.empty() ? ("Clip_" + std::to_string(i)) : Skel.Clips[i].Name;
        Node.ClipIndex = i;
        Node.PlayRate = 1.0f;
        Node.bLoop = true;
        Node.EditorPos = FVector2D(60.0f + static_cast<float>(i) * 210.0f, 95.0f);
        SM.States.push_back(Node);
    }

    if (ClipCount >= 3)
    {
        SM.Transitions.push_back({ 0, 1, "Speed", EAnimCompareOp::Greater,   40.0f,  0.35f });
        SM.Transitions.push_back({ 1, 0, "Speed", EAnimCompareOp::LessEqual, 40.0f,  0.35f });
        SM.Transitions.push_back({ 1, 2, "Speed", EAnimCompareOp::Greater,   200.0f, 0.30f });
        SM.Transitions.push_back({ 2, 1, "Speed", EAnimCompareOp::LessEqual, 200.0f, 0.30f });
    }
    else if (ClipCount == 2)
    {
        SM.Transitions.push_back({ 0, 1, "Speed", EAnimCompareOp::Greater,   50.0f, 0.35f });
        SM.Transitions.push_back({ 1, 0, "Speed", EAnimCompareOp::LessEqual, 50.0f, 0.35f });
    }

    SM.EntryState = 0;
    SM.ResetRuntime();
    return SM;
}

void FAnimStateMachine::ResetRuntime()
{
    if (States.empty())
    {
        CurrentState = 0;
    }
    else
    {
        CurrentState = std::clamp(EntryState, 0, static_cast<int32>(States.size()) - 1);
    }
    PrevState = -1;
    StateTime = 0.0f;
    PrevStateTime = 0.0f;
    BlendElapsed = 0.0f;
    BlendDuration = 0.0f;
}

void FAnimStateMachine::SetFloatParam(const FString& Name, float Value)
{
    for (auto& P : FloatParams)
    {
        if (P.Name == Name)
        {
            P.Value = std::clamp(Value, P.MinValue, P.MaxValue);
            return;
        }
    }
    FAnimFloatParam NewParam;
    NewParam.Name = Name;
    NewParam.Value = Value;
    NewParam.MinValue = std::min(0.0f, Value);
    NewParam.MaxValue = std::max(400.0f, Value);
    FloatParams.push_back(std::move(NewParam));
}

float FAnimStateMachine::GetFloatParam(const FString& Name, float DefaultVal) const
{
    for (const auto& P : FloatParams)
    {
        if (P.Name == Name) return P.Value;
    }
    return DefaultVal;
}

bool FAnimStateMachine::ForceTransitionTo(int32 TargetState, float InBlendDuration)
{
    if (TargetState < 0 || static_cast<size_t>(TargetState) >= States.size())
    {
        return false;
    }
    if (TargetState == CurrentState)
    {
        return false;
    }
    PrevState = CurrentState;
    PrevStateTime = StateTime;
    CurrentState = TargetState;
    StateTime = 0.0f;
    BlendElapsed = 0.0f;
    BlendDuration = std::max(0.0f, InBlendDuration);
    if (BlendDuration <= 1e-4f)
    {
        PrevState = -1;
    }
    return true;
}

bool FAnimStateMachine::IsBlending() const
{
    return PrevState >= 0 &&
           static_cast<size_t>(PrevState) < States.size() &&
           BlendDuration > 1e-4f &&
           BlendElapsed < BlendDuration;
}

float FAnimStateMachine::GetBlendAlpha() const
{
    if (!IsBlending()) return 1.0f;
    return SmoothStep01(BlendElapsed / BlendDuration);
}

const char* FAnimStateMachine::GetCurrentStateName() const
{
    if (CurrentState >= 0 && static_cast<size_t>(CurrentState) < States.size())
    {
        return States[static_cast<size_t>(CurrentState)].Name.c_str();
    }
    return "-";
}

const char* FAnimStateMachine::GetPrevStateName() const
{
    if (PrevState >= 0 && static_cast<size_t>(PrevState) < States.size())
    {
        return States[static_cast<size_t>(PrevState)].Name.c_str();
    }
    return "-";
}

void FAnimStateMachine::Tick(float DeltaSec, FSkeletalPoseEval& OutEval)
{
    if (States.empty())
    {
        OutEval = FSkeletalPoseEval{};
        return;
    }

    CurrentState = std::clamp(CurrentState, 0, static_cast<int32>(States.size()) - 1);
    const float SafeDt = std::max(0.0f, DeltaSec);

    // Advance current state time
    StateTime += SafeDt * std::max(0.0f, States[static_cast<size_t>(CurrentState)].PlayRate);

    // Advance active blend
    if (PrevState >= 0 && static_cast<size_t>(PrevState) < States.size())
    {
        PrevStateTime += SafeDt * std::max(0.0f, States[static_cast<size_t>(PrevState)].PlayRate);
        BlendElapsed += SafeDt;
        if (BlendElapsed >= BlendDuration)
        {
            PrevState = -1;
            BlendElapsed = 0.0f;
            BlendDuration = 0.0f;
        }
    }
    else
    {
        PrevState = -1;
    }

    // Evaluate outgoing transitions from CurrentState
    for (const auto& Tr : Transitions)
    {
        if (Tr.FromState != CurrentState) continue;
        if (Tr.ToState < 0 || static_cast<size_t>(Tr.ToState) >= States.size()) continue;
        if (Tr.ToState == CurrentState) continue;

        const float ParamVal = GetFloatParam(Tr.ParamName, 0.0f);
        if (EvaluateCondition(ParamVal, Tr.Op, Tr.Threshold))
        {
            ForceTransitionTo(Tr.ToState, Tr.BlendDuration);
            break;
        }
    }

    const FAnimStateNode& Cur = States[static_cast<size_t>(CurrentState)];
    OutEval.bUseExplicitPose = true;
    if (IsBlending())
    {
        const FAnimStateNode& Prev = States[static_cast<size_t>(PrevState)];
        OutEval.ClipA = Prev.ClipIndex;
        OutEval.TimeA = PrevStateTime;
        OutEval.bLoopA = Prev.bLoop;
        OutEval.ClipB = Cur.ClipIndex;
        OutEval.TimeB = StateTime;
        OutEval.bLoopB = Cur.bLoop;
        OutEval.BlendAlpha = GetBlendAlpha();
    }
    else
    {
        OutEval.ClipA = Cur.ClipIndex;
        OutEval.TimeA = StateTime;
        OutEval.bLoopA = Cur.bLoop;
        OutEval.ClipB = Cur.ClipIndex;
        OutEval.TimeB = StateTime;
        OutEval.bLoopB = Cur.bLoop;
        OutEval.BlendAlpha = 0.0f;
    }
}
