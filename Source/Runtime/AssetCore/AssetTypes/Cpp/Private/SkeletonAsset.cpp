#include "SkeletonAsset.h"
#include <algorithm>
#include <cmath>

namespace
{
    FVector SampleVec3Keys(const TArray<FAnimVec3Key>& Keys, float TimeSec, const FVector& DefaultVal)
    {
        if (Keys.empty()) return DefaultVal;
        if (Keys.size() == 1 || TimeSec <= Keys.front().TimeSeconds) return Keys.front().Value;
        if (TimeSec >= Keys.back().TimeSeconds) return Keys.back().Value;

        auto It = std::upper_bound(Keys.begin(), Keys.end(), TimeSec,
            [](float T, const FAnimVec3Key& K) { return T < K.TimeSeconds; });
        if (It == Keys.begin()) return Keys.front().Value;
        if (It == Keys.end())   return Keys.back().Value;
        const auto& K0 = *(It - 1);
        const auto& K1 = *It;
        const float Span = std::max(K1.TimeSeconds - K0.TimeSeconds, 1e-6f);
        const float T = std::clamp((TimeSec - K0.TimeSeconds) / Span, 0.0f, 1.0f);
        return K0.Value + (K1.Value - K0.Value) * T;
    }

    FQuat ShortestPathSlerp(const FQuat& A, const FQuat& B, float Alpha)
    {
        glm::quat Q0 = glm::normalize(A.ToGLM());
        glm::quat Q1 = glm::normalize(B.ToGLM());
        if (glm::dot(Q0, Q1) < 0.0f)
        {
            Q1 = -Q1;
        }
        const glm::quat Q = glm::normalize(glm::slerp(Q0, Q1, Alpha));
        return FQuat(Q.x, Q.y, Q.z, Q.w);
    }

    FQuat SampleQuatKeys(const TArray<FAnimQuatKey>& Keys, float TimeSec, const FQuat& DefaultVal)
    {
        if (Keys.empty()) return DefaultVal;
        if (Keys.size() == 1 || TimeSec <= Keys.front().TimeSeconds) return Keys.front().Value;
        if (TimeSec >= Keys.back().TimeSeconds) return Keys.back().Value;

        auto It = std::upper_bound(Keys.begin(), Keys.end(), TimeSec,
            [](float T, const FAnimQuatKey& K) { return T < K.TimeSeconds; });
        if (It == Keys.begin()) return Keys.front().Value;
        if (It == Keys.end())   return Keys.back().Value;
        const auto& K0 = *(It - 1);
        const auto& K1 = *It;
        const float Span = std::max(K1.TimeSeconds - K0.TimeSeconds, 1e-6f);
        const float T = std::clamp((TimeSec - K0.TimeSeconds) / Span, 0.0f, 1.0f);
        return ShortestPathSlerp(K0.Value, K1.Value, T);
    }
    void DecomposeLocalMatrix(const FMatrix& M, FVector& OutPos, FQuat& OutRot, FVector& OutScale)
    {
        OutPos = FVector(M.M[3][0], M.M[3][1], M.M[3][2]);
        glm::vec3 C0(M.M[0][0], M.M[0][1], M.M[0][2]);
        glm::vec3 C1(M.M[1][0], M.M[1][1], M.M[1][2]);
        glm::vec3 C2(M.M[2][0], M.M[2][1], M.M[2][2]);

        float Sx = std::max(glm::length(C0), 1e-6f);
        float Sy = std::max(glm::length(C1), 1e-6f);
        float Sz = std::max(glm::length(C2), 1e-6f);

        if (glm::dot(glm::cross(C0, C1), C2) < 0.0f)
        {
            Sx = -Sx;
        }
        OutScale = FVector(Sx, Sy, Sz);

        const glm::mat3 RotMat(C0 / Sx, C1 / Sy, C2 / Sz);
        const glm::quat Q = glm::normalize(glm::quat_cast(RotMat));
        OutRot = FQuat(Q.x, Q.y, Q.z, Q.w);
    }
}

void FSkeletonData::EvaluateBindLocalPose(FSkeletonLocalPose& OutPose) const
{
    const size_t N = Nodes.size();
    OutPose.Positions.assign(N, FVector::ZeroVector());
    OutPose.Rotations.assign(N, FQuat::Identity());
    OutPose.Scales.assign(N, FVector::OneVector());
    for (size_t i = 0; i < N; ++i)
    {
        DecomposeLocalMatrix(Nodes[i].LocalBindMatrix, OutPose.Positions[i], OutPose.Rotations[i], OutPose.Scales[i]);
    }
}

void FSkeletonData::EvaluateLocalPose(uint32 ClipIndex, float TimeSeconds, FSkeletonLocalPose& OutPose, bool bLoop) const
{
    EvaluateBindLocalPose(OutPose);
    if (!IsValid() || Clips.empty())
    {
        return;
    }

    const auto& Clip = Clips[std::min<uint32>(ClipIndex, static_cast<uint32>(Clips.size() - 1))];
    const float Dur = std::max(Clip.DurationSeconds, 1e-4f);
    const float SampleTime = bLoop
        ? std::fmod(std::max(0.0f, TimeSeconds), Dur)
        : std::clamp(TimeSeconds, 0.0f, Dur);

    for (const auto& Ch : Clip.Channels)
    {
        if (Ch.NodeIndex < 0 || static_cast<size_t>(Ch.NodeIndex) >= Nodes.size())
        {
            continue;
        }
        const size_t Idx = static_cast<size_t>(Ch.NodeIndex);
        if (!Ch.PositionKeys.empty())
        {
            OutPose.Positions[Idx] = SampleVec3Keys(Ch.PositionKeys, SampleTime, OutPose.Positions[Idx]);
        }
        if (!Ch.RotationKeys.empty())
        {
            OutPose.Rotations[Idx] = SampleQuatKeys(Ch.RotationKeys, SampleTime, OutPose.Rotations[Idx]);
        }
        if (!Ch.ScaleKeys.empty())
        {
            OutPose.Scales[Idx] = SampleVec3Keys(Ch.ScaleKeys, SampleTime, OutPose.Scales[Idx]);
        }
    }
}

void FSkeletonData::BlendLocalPoses(
    const FSkeletonLocalPose& A,
    const FSkeletonLocalPose& B,
    float Alpha,
    FSkeletonLocalPose& OutPose)
{
    const float T = std::clamp(Alpha, 0.0f, 1.0f);
    const size_t N = std::min(A.Positions.size(), B.Positions.size());
    OutPose.Positions.resize(N);
    OutPose.Rotations.resize(N);
    OutPose.Scales.resize(N);
    for (size_t i = 0; i < N; ++i)
    {
        OutPose.Positions[i] = A.Positions[i] + (B.Positions[i] - A.Positions[i]) * T;
        OutPose.Rotations[i] = ShortestPathSlerp(A.Rotations[i], B.Rotations[i], T);
        OutPose.Scales[i]    = A.Scales[i] + (B.Scales[i] - A.Scales[i]) * T;
    }
}

void FSkeletonData::BuildSkinningMatrices(const FSkeletonLocalPose& LocalPose, TArray<FMatrix>& OutSkinningMatrices) const
{
    OutSkinningMatrices.assign(Bones.size(), FMatrix::Identity());
    if (!IsValid())
    {
        return;
    }

    const size_t N = Nodes.size();
    TArray<FMatrix> GlobalAssimp(N, FMatrix::Identity());
    for (size_t i = 0; i < N; ++i)
    {
        FMatrix LocalMat = Nodes[i].LocalBindMatrix;
        if (i < LocalPose.Positions.size() && i < LocalPose.Rotations.size() && i < LocalPose.Scales.size())
        {
            LocalMat = FMatrix::Translation(LocalPose.Positions[i]) *
                       FMatrix::Rotation(LocalPose.Rotations[i]) *
                       FMatrix::Scale(LocalPose.Scales[i]);
        }
        const int32 ParentIdx = Nodes[i].ParentIndex;
        if (ParentIdx >= 0 && static_cast<size_t>(ParentIdx) < i)
        {
            GlobalAssimp[i] = GlobalAssimp[static_cast<size_t>(ParentIdx)] * LocalMat;
        }
        else
        {
            GlobalAssimp[i] = LocalMat;
        }
    }

    for (size_t b = 0; b < Bones.size(); ++b)
    {
        const auto& Bone = Bones[b];
        if (Bone.NodeIndex >= 0 && static_cast<size_t>(Bone.NodeIndex) < N)
        {
            const FMatrix AssimpSkin = GlobalAssimp[static_cast<size_t>(Bone.NodeIndex)] * Bone.OffsetMatrix;
            OutSkinningMatrices[b] = CoordConvertMatrix * AssimpSkin * InvCoordConvertMatrix;
        }
    }
}

void FSkeletonData::EvaluateBindPose(TArray<FMatrix>& OutSkinningMatrices) const
{
    OutSkinningMatrices.assign(Bones.size(), FMatrix::Identity());
    if (!IsValid())
    {
        return;
    }

    TArray<FMatrix> GlobalAssimp(Nodes.size(), FMatrix::Identity());
    for (size_t i = 0; i < Nodes.size(); ++i)
    {
        const auto& Node = Nodes[i];
        if (Node.ParentIndex >= 0 && static_cast<size_t>(Node.ParentIndex) < i)
        {
            GlobalAssimp[i] = GlobalAssimp[static_cast<size_t>(Node.ParentIndex)] * Node.LocalBindMatrix;
        }
        else
        {
            GlobalAssimp[i] = Node.LocalBindMatrix;
        }
    }

    for (size_t b = 0; b < Bones.size(); ++b)
    {
        const auto& Bone = Bones[b];
        if (Bone.NodeIndex >= 0 && static_cast<size_t>(Bone.NodeIndex) < Nodes.size())
        {
            const FMatrix AssimpSkin = GlobalAssimp[static_cast<size_t>(Bone.NodeIndex)] * Bone.OffsetMatrix;
            OutSkinningMatrices[b] = CoordConvertMatrix * AssimpSkin * InvCoordConvertMatrix;
        }
    }
}

void FSkeletonData::EvaluatePose(uint32 ClipIndex, float TimeSeconds, TArray<FMatrix>& OutSkinningMatrices) const
{
    if (!IsValid() || Clips.empty())
    {
        EvaluateBindPose(OutSkinningMatrices);
        return;
    }

    FSkeletonLocalPose Pose;
    EvaluateLocalPose(ClipIndex, TimeSeconds, Pose, /*bLoop=*/true);
    BuildSkinningMatrices(Pose, OutSkinningMatrices);
}

void FSkeletonData::EvaluateBlendedPose(
    uint32 ClipA, float TimeA, bool bLoopA,
    uint32 ClipB, float TimeB, bool bLoopB,
    float BlendAlpha,
    TArray<FMatrix>& OutSkinningMatrices) const
{
    if (!IsValid() || Clips.empty())
    {
        EvaluateBindPose(OutSkinningMatrices);
        return;
    }

    const float Alpha = std::clamp(BlendAlpha, 0.0f, 1.0f);
    if (Alpha <= 1e-4f)
    {
        FSkeletonLocalPose PoseA;
        EvaluateLocalPose(ClipA, TimeA, PoseA, bLoopA);
        BuildSkinningMatrices(PoseA, OutSkinningMatrices);
        return;
    }
    if (Alpha >= 1.0f - 1e-4f)
    {
        FSkeletonLocalPose PoseB;
        EvaluateLocalPose(ClipB, TimeB, PoseB, bLoopB);
        BuildSkinningMatrices(PoseB, OutSkinningMatrices);
        return;
    }

    FSkeletonLocalPose PoseA;
    FSkeletonLocalPose PoseB;
    FSkeletonLocalPose Blended;
    EvaluateLocalPose(ClipA, TimeA, PoseA, bLoopA);
    EvaluateLocalPose(ClipB, TimeB, PoseB, bLoopB);
    BlendLocalPoses(PoseA, PoseB, Alpha, Blended);
    BuildSkinningMatrices(Blended, OutSkinningMatrices);
}

bool FSkeletonData::EvaluateBoneSocketMatrix(
    const FSkeletonLocalPose& LocalPose,
    FStringView BoneName,
    const FMatrix& ComponentWorldMatrix,
    FMatrix& OutSocketWorld) const
{
    int32 TargetNodeIdx = -1;
    for (size_t i = 0; i < Nodes.size(); ++i)
    {
        if (Nodes[i].Name == BoneName)
        {
            TargetNodeIdx = static_cast<int32>(i);
            break;
        }
    }
    if (TargetNodeIdx < 0)
    {
        for (const auto& B : Bones)
        {
            if (B.Name == BoneName && B.NodeIndex >= 0 && static_cast<size_t>(B.NodeIndex) < Nodes.size())
            {
                TargetNodeIdx = B.NodeIndex;
                break;
            }
        }
    }
    if (TargetNodeIdx < 0) return false;

    TArray<FMatrix> GlobalAssimp(Nodes.size(), FMatrix::Identity());
    for (size_t i = 0; i < Nodes.size(); ++i)
    {
        const auto& Node = Nodes[i];
        FMatrix Local = Node.LocalBindMatrix;
        if (i < LocalPose.Positions.size() && i < LocalPose.Rotations.size() && i < LocalPose.Scales.size())
        {
            Local = FMatrix::Translation(LocalPose.Positions[i]) *
                    FMatrix::Rotation(LocalPose.Rotations[i]) *
                    FMatrix::Scale(LocalPose.Scales[i]);
        }
        if (Node.ParentIndex >= 0 && static_cast<size_t>(Node.ParentIndex) < i)
        {
            GlobalAssimp[i] = GlobalAssimp[static_cast<size_t>(Node.ParentIndex)] * Local;
        }
        else
        {
            GlobalAssimp[i] = Local;
        }
    }

    const FMatrix LocalSocket = CoordConvertMatrix * GlobalAssimp[static_cast<size_t>(TargetNodeIdx)] * InvCoordConvertMatrix;
    OutSocketWorld = ComponentWorldMatrix * LocalSocket;
    return true;
}

void FSkeletonData::EvaluateMorphWeights(float TimeSeconds, TArray<float>& OutWeights, bool bLoop) const
{
    OutWeights.assign(MorphTargets.size(), 0.0f);
    if (MorphTargets.empty() || MorphTracks.empty()) return;

    for (const auto& Tr : MorphTracks)
    {
        if (Tr.TargetIndex >= OutWeights.size() || Tr.Keys.empty()) continue;
        const auto& Keys = Tr.Keys;
        if (Keys.size() == 1)
        {
            OutWeights[Tr.TargetIndex] = std::clamp(Keys[0].Weight, 0.0f, 1.0f);
            continue;
        }
        const float Dur = std::max(Keys.back().TimeSeconds, 1e-4f);
        const float T = bLoop ? std::fmod(std::max(0.0f, TimeSeconds), Dur) : std::clamp(TimeSeconds, 0.0f, Dur);
        if (T <= Keys.front().TimeSeconds)
        {
            OutWeights[Tr.TargetIndex] = std::clamp(Keys.front().Weight, 0.0f, 1.0f);
            continue;
        }
        if (T >= Keys.back().TimeSeconds)
        {
            OutWeights[Tr.TargetIndex] = std::clamp(Keys.back().Weight, 0.0f, 1.0f);
            continue;
        }
        auto It = std::upper_bound(Keys.begin(), Keys.end(), T,
            [](float S, const FMorphWeightKey& K) { return S < K.TimeSeconds; });
        const auto& K0 = *(It - 1);
        const auto& K1 = *It;
        const float Span = std::max(K1.TimeSeconds - K0.TimeSeconds, 1e-6f);
        const float Alpha = std::clamp((T - K0.TimeSeconds) / Span, 0.0f, 1.0f);
        OutWeights[Tr.TargetIndex] = std::clamp(K0.Weight + (K1.Weight - K0.Weight) * Alpha, 0.0f, 1.0f);
    }
}
