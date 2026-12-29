#pragma once

#include "CoreMinimal.h"
#include "Math/UnicornMath.h"

class UWorld;
struct FSkeletalPoseEval;

// Every scene node owns a Transform component (UE LH Z-Up, 1 unit = 1 cm)
struct FTransformComponent
{
    FVector Position = FVector::ZeroVector();
    FRotator Rotation = FRotator(0.0f, 0.0f, 0.0f); // Pitch (+UP), Yaw (+Right/+Y from +X), Roll
    FVector Scale = FVector::OneVector();

    FMatrix LocalMatrix() const;
    FVector GetForwardVector() const;
    void SetFromMatrix(const FMatrix& Mat);

    bool NearlyEquals(const FTransformComponent& Other, float PosEps = 0.01f, float RotEps = 0.05f, float ScaleEps = 0.001f) const;
};

enum class EKeyInterpMode : uint8
{
    Linear     = 0,
    SmoothStep = 1,
    Step       = 2
};

inline const char* KeyInterpModeToString(EKeyInterpMode Mode)
{
    switch (Mode)
    {
    case EKeyInterpMode::Linear:     return "Linear";
    case EKeyInterpMode::SmoothStep: return "SmoothStep";
    case EKeyInterpMode::Step:       return "Step";
    default:                         return "SmoothStep";
    }
}

inline const char* KeyInterpModeToDisplayName(EKeyInterpMode Mode)
{
    switch (Mode)
    {
    case EKeyInterpMode::Linear:     return "线性 (Linear)";
    case EKeyInterpMode::SmoothStep: return "平滑 (SmoothStep)";
    case EKeyInterpMode::Step:       return "阶跃 (Step)";
    default:                         return "平滑 (SmoothStep)";
    }
}

inline EKeyInterpMode KeyInterpModeFromString(const FString& Str)
{
    if (Str == "Linear") return EKeyInterpMode::Linear;
    if (Str == "Step")   return EKeyInterpMode::Step;
    return EKeyInterpMode::SmoothStep;
}

struct FTransformKeyframe
{
    float Time = 0.0f;
    FVector Position = FVector::ZeroVector();
    FRotator Rotation = FRotator(0.0f, 0.0f, 0.0f);
    FVector Scale = FVector::OneVector();
    EKeyInterpMode InterpMode = EKeyInterpMode::SmoothStep;
};

struct FTransformTrack
{
    uint64 TargetNodeId = 0;
    FString CachedNodeName;
    bool bEnabled = true;
    TArray<FTransformKeyframe> Keyframes;

    void SortKeyframes();
    int32 AddOrUpdateKeyframe(
        float Time,
        const FTransformComponent& T,
        EKeyInterpMode Mode = EKeyInterpMode::SmoothStep,
        float Epsilon = 0.02f);
    bool RemoveKeyframe(int32 Index);
    FTransformComponent Evaluate(float Time) const;
};

struct FSkeletalAnimSection
{
    float StartTime = 0.0f;
    float EndTime = 3.0f;
    uint32 ClipIndex = 0;
    float PlayRate = 1.0f;
    bool bLoop = true;
    float StartOffset = 0.0f;
};

struct FSkeletalAnimTrack
{
    uint64 TargetNodeId = 0;
    FString CachedNodeName;
    bool bEnabled = true;
    TArray<FSkeletalAnimSection> Sections;

    void SortSections();
    int32 AddSection(const FSkeletalAnimSection& Sec);
    bool RemoveSection(int32 Index);
    bool Evaluate(float Time, FSkeletalPoseEval& OutEval) const;
};

class FAnimationSequence
{
public:
    FString Name = "默认动画序列";
    FString BgmRelativePath; // Optional per-sequence BGM (empty = inherit scene default)
    float Duration = 10.0f;
    float CurrentTime = 0.0f;
    float PlaybackRate = 1.0f;
    bool bPlaying = false;
    bool bLoop = true;
    bool bAutoKey = false;
    TArray<FTransformTrack> Tracks;
    TArray<FSkeletalAnimTrack> SkeletalTracks;

    FTransformTrack* FindTrack(uint64 NodeId);
    const FTransformTrack* FindTrack(uint64 NodeId) const;
    FTransformTrack* FindOrAddTrack(uint64 NodeId, const FString& NodeName);
    bool RemoveTrack(uint64 NodeId);

    FSkeletalAnimTrack* FindSkeletalTrack(uint64 NodeId);
    const FSkeletalAnimTrack* FindSkeletalTrack(uint64 NodeId) const;
    FSkeletalAnimTrack* FindOrAddSkeletalTrack(uint64 NodeId, const FString& NodeName);
    bool RemoveSkeletalTrack(uint64 NodeId);

    bool HasAnyTracks() const { return !Tracks.empty() || !SkeletalTracks.empty(); }

    void AdvanceAndEvaluate(UWorld& World, float DeltaSec);
    void EvaluateAndApply(UWorld& World, float Time);

    bool SaveToFile(const FString& FilePath) const;
    bool LoadFromFile(const FString& FilePath, const UWorld& World);
};
