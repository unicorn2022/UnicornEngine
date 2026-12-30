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
    ActiveMontage = FAnimMontageState{};
    PendingTriggers.clear();
    FiredNotifies.clear();
}

void FAnimStateMachine::SetBoolParam(const FString& Name, bool bValue)
{
    for (auto& P : BoolParams)
    {
        if (P.Name == Name)
        {
            P.Value = bValue;
            return;
        }
    }
    BoolParams.push_back({ Name, bValue });
}

bool FAnimStateMachine::GetBoolParam(const FString& Name, bool bDefault) const
{
    for (const auto& P : BoolParams)
    {
        if (P.Name == Name) return P.Value;
    }
    return bDefault;
}

void FAnimStateMachine::FireTrigger(const FString& Name)
{
    if (std::find(PendingTriggers.begin(), PendingTriggers.end(), Name) == PendingTriggers.end())
    {
        PendingTriggers.push_back(Name);
    }
}

bool FAnimStateMachine::ConsumeTrigger(const FString& Name)
{
    auto It = std::find(PendingTriggers.begin(), PendingTriggers.end(), Name);
    if (It == PendingTriggers.end()) return false;
    PendingTriggers.erase(It);
    return true;
}

void FAnimStateMachine::PlayMontage(uint32 ClipIndex, float DurationSec, float BlendInSec, float BlendOutSec, float PlayRate)
{
    ActiveMontage.bActive = true;
    ActiveMontage.ClipIndex = ClipIndex;
    ActiveMontage.DurationSec = std::max(0.05f, DurationSec);
    ActiveMontage.BlendInSec = std::max(0.01f, BlendInSec);
    ActiveMontage.BlendOutSec = std::max(0.01f, BlendOutSec);
    ActiveMontage.PlayRate = std::max(0.01f, PlayRate);
    ActiveMontage.ElapsedSec = 0.0f;
    ActiveMontage.PrevElapsedSec = 0.0f;
    ActiveMontage.bStopping = false;
}

void FAnimStateMachine::StopMontage()
{
    ActiveMontage.bStopping = true;
}

void FAnimStateMachine::AddNotify(uint32 ClipIndex, float TimeSec, const FString& NotifyName)
{
    Notifies.push_back({ ClipIndex, std::max(0.0f, TimeSec), NotifyName });
}

void FAnimStateMachine::DrainFiredNotifies(TArray<FString>& OutNotifies)
{
    OutNotifies = std::move(FiredNotifies);
    FiredNotifies.clear();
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
    const float PrevStateTimeLocal = StateTime;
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

    // Evaluate outgoing transitions from CurrentState (float, bool, trigger)
    for (const auto& Tr : Transitions)
    {
        if (Tr.FromState != CurrentState) continue;
        if (Tr.ToState < 0 || static_cast<size_t>(Tr.ToState) >= States.size()) continue;
        if (Tr.ToState == CurrentState) continue;

        bool bTriggered = false;
        if (Tr.Op == EAnimCompareOp::BoolTrue)
        {
            bTriggered = GetBoolParam(Tr.ParamName, false);
        }
        else if (Tr.Op == EAnimCompareOp::BoolFalse)
        {
            bTriggered = !GetBoolParam(Tr.ParamName, false);
        }
        else if (Tr.Op == EAnimCompareOp::Trigger)
        {
            bTriggered = ConsumeTrigger(Tr.ParamName);
        }
        else
        {
            bTriggered = EvaluateCondition(GetFloatParam(Tr.ParamName, 0.0f), Tr.Op, Tr.Threshold);
        }
        if (bTriggered)
        {
            ForceTransitionTo(Tr.ToState, Tr.BlendDuration);
            break;
        }
    }

    const FAnimStateNode& Cur = States[static_cast<size_t>(CurrentState)];
    // Fire locomotion clip notifies crossed this tick
    for (const auto& N : Notifies)
    {
        if (N.ClipIndex == Cur.ClipIndex && N.TimeSec >= PrevStateTimeLocal && N.TimeSec < StateTime)
        {
            FiredNotifies.push_back(N.NotifyName);
        }
    }

    OutEval.bUseExplicitPose = true;
    if (ActiveMontage.bActive)
    {
        ActiveMontage.PrevElapsedSec = ActiveMontage.ElapsedSec;
        ActiveMontage.ElapsedSec += SafeDt * ActiveMontage.PlayRate;
        for (const auto& N : Notifies)
        {
            if (N.ClipIndex == ActiveMontage.ClipIndex &&
                N.TimeSec >= ActiveMontage.PrevElapsedSec && N.TimeSec < ActiveMontage.ElapsedSec)
            {
                FiredNotifies.push_back(N.NotifyName);
            }
        }
        if (ActiveMontage.ElapsedSec >= ActiveMontage.DurationSec || ActiveMontage.bStopping)
        {
            ActiveMontage.bActive = false;
        }
        else
        {
            float W = 1.0f;
            if (ActiveMontage.ElapsedSec < ActiveMontage.BlendInSec)
            {
                W = SmoothStep01(ActiveMontage.ElapsedSec / ActiveMontage.BlendInSec);
            }
            else if (ActiveMontage.DurationSec - ActiveMontage.ElapsedSec < ActiveMontage.BlendOutSec)
            {
                W = SmoothStep01((ActiveMontage.DurationSec - ActiveMontage.ElapsedSec) / ActiveMontage.BlendOutSec);
            }
            OutEval.ClipA = Cur.ClipIndex;
            OutEval.TimeA = StateTime;
            OutEval.bLoopA = Cur.bLoop;
            OutEval.ClipB = ActiveMontage.ClipIndex;
            OutEval.TimeB = ActiveMontage.ElapsedSec;
            OutEval.bLoopB = false;
            OutEval.BlendAlpha = W;
            return;
        }
    }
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
