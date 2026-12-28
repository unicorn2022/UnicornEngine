#pragma once

#include "CoreMinimal.h"
#include "Math/UnicornMath.h"

struct FBoneInfluence
{
    uint32 BoneIndices[4]{ 0, 0, 0, 0 };
    float BoneWeights[4]{ 1.0f, 0.0f, 0.0f, 0.0f };
};

struct FSkeletonNode
{
    FString Name;
    int32 ParentIndex = -1;
    int32 BoneIndex = -1;
    FMatrix LocalBindMatrix = FMatrix::Identity(); // Assimp local space
};

struct FSkeletonBone
{
    FString Name;
    int32 NodeIndex = -1;
    FMatrix OffsetMatrix = FMatrix::Identity(); // Assimp mesh space -> bone local space
};

struct FAnimVec3Key
{
    float TimeSeconds = 0.0f;
    FVector Value = FVector::ZeroVector();
};

struct FAnimQuatKey
{
    float TimeSeconds = 0.0f;
    FQuat Value = FQuat::Identity();
};

struct FSkeletalAnimChannel
{
    int32 NodeIndex = -1;
    TArray<FAnimVec3Key> PositionKeys;
    TArray<FAnimQuatKey> RotationKeys;
    TArray<FAnimVec3Key> ScaleKeys;
};

struct FSkeletalAnimationClip
{
    FString Name;
    float DurationSeconds = 1.0f;
    float TicksPerSecond = 25.0f;
    TArray<FSkeletalAnimChannel> Channels;
};

struct FSkeletonData
{
    static constexpr uint32 MaxGpuBones = 128;

    TArray<FSkeletonNode> Nodes;
    TArray<FSkeletonBone> Bones;
    TArray<FSkeletalAnimationClip> Clips;
    TArray<FBoneInfluence> VertexInfluences; // 1:1 with LOD0.Vertices

    // Basis conversion between Assimp source space (RH Y-Up meters) and Unicorn space (LH Z-Up cm)
    FMatrix CoordConvertMatrix = FMatrix::Identity();
    FMatrix InvCoordConvertMatrix = FMatrix::Identity();

    bool IsValid() const { return !Bones.empty() && !Nodes.empty(); }
    uint32 GetBoneCount() const { return static_cast<uint32>(Bones.size()); }
    uint32 GetClipCount() const { return static_cast<uint32>(Clips.size()); }

    void EvaluateBindPose(TArray<FMatrix>& OutSkinningMatrices) const;
    void EvaluatePose(uint32 ClipIndex, float TimeSeconds, TArray<FMatrix>& OutSkinningMatrices) const;
};
