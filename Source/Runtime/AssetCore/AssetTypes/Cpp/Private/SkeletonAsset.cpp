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

        for (size_t i = 0; i + 1 < Keys.size(); ++i)
        {
            const auto& K0 = Keys[i];
            const auto& K1 = Keys[i + 1];
            if (TimeSec >= K0.TimeSeconds && TimeSec <= K1.TimeSeconds)
            {
                const float Span = std::max(K1.TimeSeconds - K0.TimeSeconds, 1e-6f);
                const float T = std::clamp((TimeSec - K0.TimeSeconds) / Span, 0.0f, 1.0f);
                return K0.Value + (K1.Value - K0.Value) * T;
            }
        }
        return Keys.back().Value;
    }

    FQuat SampleQuatKeys(const TArray<FAnimQuatKey>& Keys, float TimeSec, const FQuat& DefaultVal)
    {
        if (Keys.empty()) return DefaultVal;
        if (Keys.size() == 1 || TimeSec <= Keys.front().TimeSeconds) return Keys.front().Value;
        if (TimeSec >= Keys.back().TimeSeconds) return Keys.back().Value;

        for (size_t i = 0; i + 1 < Keys.size(); ++i)
        {
            const auto& K0 = Keys[i];
            const auto& K1 = Keys[i + 1];
            if (TimeSec >= K0.TimeSeconds && TimeSec <= K1.TimeSeconds)
            {
                const float Span = std::max(K1.TimeSeconds - K0.TimeSeconds, 1e-6f);
                const float T = std::clamp((TimeSec - K0.TimeSeconds) / Span, 0.0f, 1.0f);
                const glm::quat Q0 = glm::normalize(K0.Value.ToGLM());
                const glm::quat Q1 = glm::normalize(K1.Value.ToGLM());
                const glm::quat Q = glm::normalize(glm::slerp(Q0, Q1, T));
                return FQuat(Q.x, Q.y, Q.z, Q.w);
            }
        }
        return Keys.back().Value;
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

    const auto& Clip = Clips[std::min<uint32>(ClipIndex, static_cast<uint32>(Clips.size() - 1))];
    const float Dur = std::max(Clip.DurationSeconds, 1e-4f);
    const float WrappedTime = std::fmod(std::max(0.0f, TimeSeconds), Dur);

    TArray<FMatrix> LocalMats(Nodes.size(), FMatrix::Identity());
    for (size_t i = 0; i < Nodes.size(); ++i)
    {
        LocalMats[i] = Nodes[i].LocalBindMatrix;
    }

    for (const auto& Ch : Clip.Channels)
    {
        if (Ch.NodeIndex < 0 || static_cast<size_t>(Ch.NodeIndex) >= Nodes.size())
        {
            continue;
        }
        const FVector Pos = SampleVec3Keys(Ch.PositionKeys, WrappedTime, FVector::ZeroVector());
        const FQuat Rot = SampleQuatKeys(Ch.RotationKeys, WrappedTime, FQuat::Identity());
        const FVector Scale = SampleVec3Keys(Ch.ScaleKeys, WrappedTime, FVector::OneVector());
        LocalMats[static_cast<size_t>(Ch.NodeIndex)] =
            FMatrix::Translation(Pos) * FMatrix::Rotation(Rot) * FMatrix::Scale(Scale);
    }

    TArray<FMatrix> GlobalAssimp(Nodes.size(), FMatrix::Identity());
    for (size_t i = 0; i < Nodes.size(); ++i)
    {
        const int32 ParentIdx = Nodes[i].ParentIndex;
        if (ParentIdx >= 0 && static_cast<size_t>(ParentIdx) < i)
        {
            GlobalAssimp[i] = GlobalAssimp[static_cast<size_t>(ParentIdx)] * LocalMats[i];
        }
        else
        {
            GlobalAssimp[i] = LocalMats[i];
        }
    }

    OutSkinningMatrices.assign(Bones.size(), FMatrix::Identity());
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
