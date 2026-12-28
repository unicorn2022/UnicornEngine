#include "AnimationSequence.h"
#include "World.h"

#include <algorithm>
#include <cctype>
#include <cmath>
#include <cstdio>
#include <filesystem>
#include <fstream>
#include <sstream>

namespace
{
    FRotator DirectionToRotator(const FVector& Dir)
    {
        const FVector N = Dir.GetSafeNormal();
        const float YawDeg = RadiansToDegrees(std::atan2(N.Y, N.X));
        const float PitchDeg = RadiansToDegrees(std::asin(std::clamp(N.Z, -0.9999f, 0.9999f)));
        return FRotator(PitchDeg, YawDeg, 0.0f);
    }

    FVector TransformPositionFromMatrix(const FMatrix& M)
    {
        return FVector(M.M[3][0], M.M[3][1], M.M[3][2]);
    }

    float LerpFloat(float A, float B, float T)
    {
        return A + (B - A) * T;
    }

    FVector LerpVec(const FVector& A, const FVector& B, float T)
    {
        return FVector(LerpFloat(A.X, B.X, T), LerpFloat(A.Y, B.Y, T), LerpFloat(A.Z, B.Z, T));
    }

    float LerpAngleDeg(float A, float B, float T)
    {
        float Delta = std::fmod(B - A, 360.0f);
        if (Delta > 180.0f)  Delta -= 360.0f;
        if (Delta < -180.0f) Delta += 360.0f;
        return A + Delta * T;
    }

    FRotator LerpRotator(const FRotator& A, const FRotator& B, float T)
    {
        return FRotator(
            LerpAngleDeg(A.Pitch, B.Pitch, T),
            LerpAngleDeg(A.Yaw, B.Yaw, T),
            LerpAngleDeg(A.Roll, B.Roll, T));
    }

    FString EscapeJson(const FString& In)
    {
        FString Out;
        Out.reserve(In.size() + 8);
        for (char C : In)
        {
            switch (C)
            {
            case '\"': Out += "\\\""; break;
            case '\\': Out += "\\\\"; break;
            case '\n': Out += "\\n"; break;
            case '\r': Out += "\\r"; break;
            case '\t': Out += "\\t"; break;
            default:   Out.push_back(C); break;
            }
        }
        return Out;
    }

    // Minimal recursive-descent JSON reader for .useq animation sequence files
    class FMiniJsonReader
    {
    public:
        explicit FMiniJsonReader(const FString& InText) : Text(InText) {}

        void SkipWS()
        {
            while (Pos < Text.size() && std::isspace(static_cast<unsigned char>(Text[Pos])))
            {
                ++Pos;
            }
        }

        bool Match(char C)
        {
            SkipWS();
            if (Pos < Text.size() && Text[Pos] == C)
            {
                ++Pos;
                return true;
            }
            return false;
        }

        char Peek()
        {
            SkipWS();
            return (Pos < Text.size()) ? Text[Pos] : '\0';
        }

        bool ReadString(FString& Out)
        {
            SkipWS();
            if (Pos >= Text.size() || Text[Pos] != '\"') return false;
            ++Pos;
            Out.clear();
            while (Pos < Text.size())
            {
                const char C = Text[Pos++];
                if (C == '\"') return true;
                if (C == '\\' && Pos < Text.size())
                {
                    const char E = Text[Pos++];
                    switch (E)
                    {
                    case '\"': Out.push_back('\"'); break;
                    case '\\': Out.push_back('\\'); break;
                    case 'n':  Out.push_back('\n'); break;
                    case 'r':  Out.push_back('\r'); break;
                    case 't':  Out.push_back('\t'); break;
                    default:   Out.push_back(E); break;
                    }
                }
                else
                {
                    Out.push_back(C);
                }
            }
            return false;
        }

        bool ReadDouble(double& Out)
        {
            SkipWS();
            const char* Start = Text.c_str() + Pos;
            char* End = nullptr;
            Out = std::strtod(Start, &End);
            if (End == Start) return false;
            Pos = static_cast<size_t>(End - Text.c_str());
            return true;
        }

        bool ReadBool(bool& Out)
        {
            SkipWS();
            if (Text.compare(Pos, 4, "true") == 0)  { Pos += 4; Out = true; return true; }
            if (Text.compare(Pos, 5, "false") == 0) { Pos += 5; Out = false; return true; }
            return false;
        }

        bool ReadVec3(FVector& Out)
        {
            if (!Match('[')) return false;
            double X = 0.0, Y = 0.0, Z = 0.0;
            if (!ReadDouble(X) || !Match(',') || !ReadDouble(Y) || !Match(',') || !ReadDouble(Z) || !Match(']'))
                return false;
            Out = FVector(static_cast<float>(X), static_cast<float>(Y), static_cast<float>(Z));
            return true;
        }

        bool ReadRotator(FRotator& Out)
        {
            if (!Match('[')) return false;
            double P = 0.0, Y = 0.0, R = 0.0;
            if (!ReadDouble(P) || !Match(',') || !ReadDouble(Y) || !Match(',') || !ReadDouble(R) || !Match(']'))
                return false;
            Out = FRotator(static_cast<float>(P), static_cast<float>(Y), static_cast<float>(R));
            return true;
        }

        void SkipValue()
        {
            const char C = Peek();
            if (C == '\"') { FString Tmp; ReadString(Tmp); }
            else if (C == '{')
            {
                Match('{');
                while (Peek() != '}' && Peek() != '\0')
                {
                    FString K;
                    if (!ReadString(K) || !Match(':')) return;
                    SkipValue();
                    Match(',');
                }
                Match('}');
            }
            else if (C == '[')
            {
                Match('[');
                while (Peek() != ']' && Peek() != '\0')
                {
                    SkipValue();
                    Match(',');
                }
                Match(']');
            }
            else if (C == 't') { bool B; ReadBool(B); }
            else if (C == 'f') { bool B; ReadBool(B); }
            else if (C == 'n' && Text.compare(Pos, 4, "null") == 0) { Pos += 4; }
            else { double D; if (!ReadDouble(D)) ++Pos; }
        }

    private:
        const FString& Text;
        size_t Pos = 0;
    };
}

// ============================================================================
// FTransformComponent
// ============================================================================
FMatrix FTransformComponent::LocalMatrix() const
{
    const glm::quat QZ = glm::angleAxis(DegreesToRadians(Rotation.Yaw), glm::vec3(0.0f, 0.0f, 1.0f));
    // Negative pitch around +Y so positive Pitch tilts +X forward upward (+Z)
    const glm::quat QY = glm::angleAxis(DegreesToRadians(-Rotation.Pitch), glm::vec3(0.0f, 1.0f, 0.0f));
    const glm::quat QX = glm::angleAxis(DegreesToRadians(Rotation.Roll), glm::vec3(1.0f, 0.0f, 0.0f));
    const glm::quat Q = QZ * QY * QX;
    return FMatrix::Translation(Position) *
           FMatrix::Rotation(FQuat(Q.x, Q.y, Q.z, Q.w)) *
           FMatrix::Scale(Scale);
}

FVector FTransformComponent::GetForwardVector() const
{
    const float YawRad = DegreesToRadians(Rotation.Yaw);
    const float PitchRad = DegreesToRadians(Rotation.Pitch);
    return FVector(
        std::cos(PitchRad) * std::cos(YawRad),
        std::cos(PitchRad) * std::sin(YawRad),
        std::sin(PitchRad)).GetSafeNormal();
}

void FTransformComponent::SetFromMatrix(const FMatrix& Mat)
{
    Position = TransformPositionFromMatrix(Mat);
    const glm::vec3 C0(Mat.M[0][0], Mat.M[0][1], Mat.M[0][2]);
    const glm::vec3 C1(Mat.M[1][0], Mat.M[1][1], Mat.M[1][2]);
    const glm::vec3 C2(Mat.M[2][0], Mat.M[2][1], Mat.M[2][2]);
    Scale.X = std::max(0.01f, glm::length(C0));
    Scale.Y = std::max(0.01f, glm::length(C1));
    Scale.Z = std::max(0.01f, glm::length(C2));
    const glm::vec3 Fwd = C0 / Scale.X;
    Rotation = DirectionToRotator(FVector(Fwd.x, Fwd.y, Fwd.z));
}

bool FTransformComponent::NearlyEquals(const FTransformComponent& Other, float PosEps, float RotEps, float ScaleEps) const
{
    return std::abs(Position.X - Other.Position.X) <= PosEps &&
           std::abs(Position.Y - Other.Position.Y) <= PosEps &&
           std::abs(Position.Z - Other.Position.Z) <= PosEps &&
           std::abs(Rotation.Pitch - Other.Rotation.Pitch) <= RotEps &&
           std::abs(Rotation.Yaw - Other.Rotation.Yaw) <= RotEps &&
           std::abs(Rotation.Roll - Other.Rotation.Roll) <= RotEps &&
           std::abs(Scale.X - Other.Scale.X) <= ScaleEps &&
           std::abs(Scale.Y - Other.Scale.Y) <= ScaleEps &&
           std::abs(Scale.Z - Other.Scale.Z) <= ScaleEps;
}

// ============================================================================
// FTransformTrack
// ============================================================================
void FTransformTrack::SortKeyframes()
{
    std::stable_sort(Keyframes.begin(), Keyframes.end(),
        [](const FTransformKeyframe& A, const FTransformKeyframe& B)
        {
            return A.Time < B.Time;
        });
}

int32 FTransformTrack::AddOrUpdateKeyframe(
    float Time,
    const FTransformComponent& T,
    EKeyInterpMode Mode,
    float Epsilon)
{
    const float ClampedTime = std::max(0.0f, Time);
    for (size_t i = 0; i < Keyframes.size(); ++i)
    {
        if (std::abs(Keyframes[i].Time - ClampedTime) <= Epsilon)
        {
            Keyframes[i].Time = ClampedTime;
            Keyframes[i].Position = T.Position;
            Keyframes[i].Rotation = T.Rotation;
            Keyframes[i].Scale = T.Scale;
            Keyframes[i].InterpMode = Mode;
            return static_cast<int32>(i);
        }
    }

    FTransformKeyframe KF;
    KF.Time = ClampedTime;
    KF.Position = T.Position;
    KF.Rotation = T.Rotation;
    KF.Scale = T.Scale;
    KF.InterpMode = Mode;
    Keyframes.push_back(KF);
    SortKeyframes();

    for (size_t i = 0; i < Keyframes.size(); ++i)
    {
        if (std::abs(Keyframes[i].Time - ClampedTime) <= 1e-4f)
        {
            return static_cast<int32>(i);
        }
    }
    return static_cast<int32>(Keyframes.size()) - 1;
}

bool FTransformTrack::RemoveKeyframe(int32 Index)
{
    if (Index < 0 || static_cast<size_t>(Index) >= Keyframes.size())
    {
        return false;
    }
    Keyframes.erase(Keyframes.begin() + Index);
    return true;
}

FTransformComponent FTransformTrack::Evaluate(float Time) const
{
    FTransformComponent Out;
    if (Keyframes.empty())
    {
        return Out;
    }
    if (Keyframes.size() == 1 || Time <= Keyframes.front().Time)
    {
        Out.Position = Keyframes.front().Position;
        Out.Rotation = Keyframes.front().Rotation;
        Out.Scale = Keyframes.front().Scale;
        return Out;
    }
    if (Time >= Keyframes.back().Time)
    {
        Out.Position = Keyframes.back().Position;
        Out.Rotation = Keyframes.back().Rotation;
        Out.Scale = Keyframes.back().Scale;
        return Out;
    }

    for (size_t i = 0; i + 1 < Keyframes.size(); ++i)
    {
        const FTransformKeyframe& A = Keyframes[i];
        const FTransformKeyframe& B = Keyframes[i + 1];
        if (Time >= A.Time && Time <= B.Time)
        {
            if (A.InterpMode == EKeyInterpMode::Step)
            {
                Out.Position = A.Position;
                Out.Rotation = A.Rotation;
                Out.Scale = A.Scale;
                return Out;
            }
            const float Span = std::max(B.Time - A.Time, 1e-5f);
            float Alpha = std::clamp((Time - A.Time) / Span, 0.0f, 1.0f);
            if (A.InterpMode == EKeyInterpMode::SmoothStep)
            {
                Alpha = Alpha * Alpha * (3.0f - 2.0f * Alpha);
            }
            Out.Position = LerpVec(A.Position, B.Position, Alpha);
            Out.Rotation = LerpRotator(A.Rotation, B.Rotation, Alpha);
            Out.Scale = LerpVec(A.Scale, B.Scale, Alpha);
            return Out;
        }
    }

    Out.Position = Keyframes.back().Position;
    Out.Rotation = Keyframes.back().Rotation;
    Out.Scale = Keyframes.back().Scale;
    return Out;
}

// ============================================================================
// FSkeletalAnimTrack
// ============================================================================
void FSkeletalAnimTrack::SortSections()
{
    std::stable_sort(Sections.begin(), Sections.end(),
        [](const FSkeletalAnimSection& A, const FSkeletalAnimSection& B)
        {
            if (std::abs(A.StartTime - B.StartTime) > 1e-4f)
                return A.StartTime < B.StartTime;
            return A.EndTime < B.EndTime;
        });
}

int32 FSkeletalAnimTrack::AddSection(const FSkeletalAnimSection& Sec)
{
    FSkeletalAnimSection Copy = Sec;
    Copy.StartTime = std::max(0.0f, Copy.StartTime);
    Copy.EndTime = std::max(Copy.StartTime + 0.1f, Copy.EndTime);
    Copy.PlayRate = std::clamp(Copy.PlayRate, 0.0f, 8.0f);
    Sections.push_back(Copy);
    SortSections();
    for (size_t i = 0; i < Sections.size(); ++i)
    {
        if (std::abs(Sections[i].StartTime - Copy.StartTime) <= 1e-4f &&
            std::abs(Sections[i].EndTime - Copy.EndTime) <= 1e-4f &&
            Sections[i].ClipIndex == Copy.ClipIndex)
        {
            return static_cast<int32>(i);
        }
    }
    return static_cast<int32>(Sections.size()) - 1;
}

bool FSkeletalAnimTrack::RemoveSection(int32 Index)
{
    if (Index < 0 || static_cast<size_t>(Index) >= Sections.size())
    {
        return false;
    }
    Sections.erase(Sections.begin() + Index);
    return true;
}

bool FSkeletalAnimTrack::Evaluate(float Time, FSkeletalPoseEval& OutEval) const
{
    if (Sections.empty())
    {
        OutEval.bUseExplicitPose = false;
        return false;
    }

    TArray<const FSkeletalAnimSection*> Active;
    Active.reserve(4);
    for (const auto& Sec : Sections)
    {
        if (Time >= Sec.StartTime && Time <= Sec.EndTime)
        {
            Active.push_back(&Sec);
        }
    }

    if (Active.empty())
    {
        // Hold the most recent section that started before Time (or the first section)
        const FSkeletalAnimSection* Hold = &Sections.front();
        float LocalT = 0.0f;
        if (Time > Sections.front().StartTime)
        {
            for (const auto& Sec : Sections)
            {
                if (Sec.StartTime <= Time && Sec.EndTime >= Hold->EndTime)
                {
                    Hold = &Sec;
                }
            }
            const float Span = std::max(0.0f, Hold->EndTime - Hold->StartTime);
            LocalT = Hold->StartOffset + std::clamp(Time - Hold->StartTime, 0.0f, Span) * Hold->PlayRate;
        }
        else
        {
            LocalT = Hold->StartOffset;
        }
        OutEval.bUseExplicitPose = true;
        OutEval.ClipA = Hold->ClipIndex;
        OutEval.TimeA = std::max(0.0f, LocalT);
        OutEval.bLoopA = Hold->bLoop;
        OutEval.ClipB = Hold->ClipIndex;
        OutEval.TimeB = OutEval.TimeA;
        OutEval.bLoopB = Hold->bLoop;
        OutEval.BlendAlpha = 0.0f;
        return true;
    }

    if (Active.size() == 1)
    {
        const FSkeletalAnimSection& S = *Active[0];
        OutEval.bUseExplicitPose = true;
        OutEval.ClipA = S.ClipIndex;
        OutEval.TimeA = std::max(0.0f, S.StartOffset + (Time - S.StartTime) * S.PlayRate);
        OutEval.bLoopA = S.bLoop;
        OutEval.ClipB = S.ClipIndex;
        OutEval.TimeB = OutEval.TimeA;
        OutEval.bLoopB = S.bLoop;
        OutEval.BlendAlpha = 0.0f;
        return true;
    }

    // Two or more overlapping sections: cross-fade between the latest two by StartTime
    std::stable_sort(Active.begin(), Active.end(),
        [](const FSkeletalAnimSection* A, const FSkeletalAnimSection* B)
        {
            return A->StartTime < B->StartTime;
        });
    const FSkeletalAnimSection& SA = *Active[Active.size() - 2];
    const FSkeletalAnimSection& SB = *Active[Active.size() - 1];
    const float OverlapStart = SB.StartTime;
    const float OverlapEnd = std::min(SA.EndTime, SB.EndTime);
    const float RawAlpha = std::clamp((Time - OverlapStart) / std::max(OverlapEnd - OverlapStart, 1e-4f), 0.0f, 1.0f);
    const float BlendAlpha = RawAlpha * RawAlpha * (3.0f - 2.0f * RawAlpha);

    OutEval.bUseExplicitPose = true;
    OutEval.ClipA = SA.ClipIndex;
    OutEval.TimeA = std::max(0.0f, SA.StartOffset + (Time - SA.StartTime) * SA.PlayRate);
    OutEval.bLoopA = SA.bLoop;
    OutEval.ClipB = SB.ClipIndex;
    OutEval.TimeB = std::max(0.0f, SB.StartOffset + (Time - SB.StartTime) * SB.PlayRate);
    OutEval.bLoopB = SB.bLoop;
    OutEval.BlendAlpha = BlendAlpha;
    return true;
}

// ============================================================================
// FAnimationSequence
// ============================================================================
FTransformTrack* FAnimationSequence::FindTrack(uint64 NodeId)
{
    for (auto& Track : Tracks)
    {
        if (Track.TargetNodeId == NodeId) return &Track;
    }
    return nullptr;
}

const FTransformTrack* FAnimationSequence::FindTrack(uint64 NodeId) const
{
    for (const auto& Track : Tracks)
    {
        if (Track.TargetNodeId == NodeId) return &Track;
    }
    return nullptr;
}

FTransformTrack* FAnimationSequence::FindOrAddTrack(uint64 NodeId, const FString& NodeName)
{
    if (FTransformTrack* Existing = FindTrack(NodeId))
    {
        if (!NodeName.empty()) Existing->CachedNodeName = NodeName;
        return Existing;
    }
    FTransformTrack Track;
    Track.TargetNodeId = NodeId;
    Track.CachedNodeName = NodeName;
    Track.bEnabled = true;
    Tracks.push_back(std::move(Track));
    return &Tracks.back();
}

bool FAnimationSequence::RemoveTrack(uint64 NodeId)
{
    const size_t OldSize = Tracks.size();
    Tracks.erase(std::remove_if(Tracks.begin(), Tracks.end(),
        [NodeId](const FTransformTrack& T) { return T.TargetNodeId == NodeId; }), Tracks.end());
    return Tracks.size() != OldSize;
}

FSkeletalAnimTrack* FAnimationSequence::FindSkeletalTrack(uint64 NodeId)
{
    for (auto& Track : SkeletalTracks)
    {
        if (Track.TargetNodeId == NodeId) return &Track;
    }
    return nullptr;
}

const FSkeletalAnimTrack* FAnimationSequence::FindSkeletalTrack(uint64 NodeId) const
{
    for (const auto& Track : SkeletalTracks)
    {
        if (Track.TargetNodeId == NodeId) return &Track;
    }
    return nullptr;
}

FSkeletalAnimTrack* FAnimationSequence::FindOrAddSkeletalTrack(uint64 NodeId, const FString& NodeName)
{
    if (FSkeletalAnimTrack* Existing = FindSkeletalTrack(NodeId))
    {
        if (!NodeName.empty()) Existing->CachedNodeName = NodeName;
        return Existing;
    }
    FSkeletalAnimTrack Track;
    Track.TargetNodeId = NodeId;
    Track.CachedNodeName = NodeName;
    Track.bEnabled = true;
    SkeletalTracks.push_back(std::move(Track));
    return &SkeletalTracks.back();
}

bool FAnimationSequence::RemoveSkeletalTrack(uint64 NodeId)
{
    const size_t OldSize = SkeletalTracks.size();
    SkeletalTracks.erase(std::remove_if(SkeletalTracks.begin(), SkeletalTracks.end(),
        [NodeId](const FSkeletalAnimTrack& T) { return T.TargetNodeId == NodeId; }), SkeletalTracks.end());
    return SkeletalTracks.size() != OldSize;
}

void FAnimationSequence::AdvanceAndEvaluate(UWorld& World, float DeltaSec)
{
    if (!bPlaying) return;
    const float SafeDuration = std::max(0.1f, Duration);
    CurrentTime += DeltaSec * PlaybackRate;
    if (CurrentTime >= SafeDuration)
    {
        if (bLoop)
        {
            CurrentTime = std::fmod(CurrentTime, SafeDuration);
        }
        else
        {
            CurrentTime = SafeDuration;
            bPlaying = false;
        }
    }
    else if (CurrentTime < 0.0f)
    {
        if (bLoop)
        {
            CurrentTime = SafeDuration + std::fmod(CurrentTime, SafeDuration);
        }
        else
        {
            CurrentTime = 0.0f;
            bPlaying = false;
        }
    }
    EvaluateAndApply(World, CurrentTime);
}

void FAnimationSequence::EvaluateAndApply(UWorld& World, float Time)
{
    for (const auto& Track : Tracks)
    {
        if (!Track.bEnabled || Track.Keyframes.empty()) continue;
        FSceneNode* Node = World.FindNode(Track.TargetNodeId);
        if (!Node) continue;
        Node->Transform = Track.Evaluate(Time);
    }

    for (const auto& SkTrack : SkeletalTracks)
    {
        if (!SkTrack.bEnabled) continue;
        FSceneNode* Node = World.FindNode(SkTrack.TargetNodeId);
        if (!Node || Node->Type != ESceneNodeType::SkeletalMesh) continue;
        if (Node->SkelAnimMode != ESkeletalAnimMode::Sequencer) continue;
        SkTrack.Evaluate(Time, Node->SkelPoseEval);
    }
}

bool FAnimationSequence::SaveToFile(const FString& FilePath) const
{
    std::filesystem::path P(FilePath);
    if (P.has_parent_path())
    {
        std::error_code EC;
        std::filesystem::create_directories(P.parent_path(), EC);
    }

    std::ofstream Out(FilePath, std::ios::binary | std::ios::trunc);
    if (!Out.is_open())
    {
        UNICORN_LOG(LogTemp, Error, "保存动画序列失败，无法打开文件: %s", FilePath.c_str());
        return false;
    }

    Out << "{\n";
    Out << "  \"Name\": \"" << EscapeJson(Name) << "\",\n";
    Out << "  \"Duration\": " << Duration << ",\n";
    Out << "  \"PlaybackRate\": " << PlaybackRate << ",\n";
    Out << "  \"bLoop\": " << (bLoop ? "true" : "false") << ",\n";
    Out << "  \"Tracks\": [\n";

    for (size_t ti = 0; ti < Tracks.size(); ++ti)
    {
        const auto& Tr = Tracks[ti];
        Out << "    {\n";
        Out << "      \"TargetNodeId\": " << Tr.TargetNodeId << ",\n";
        Out << "      \"CachedNodeName\": \"" << EscapeJson(Tr.CachedNodeName) << "\",\n";
        Out << "      \"bEnabled\": " << (Tr.bEnabled ? "true" : "false") << ",\n";
        Out << "      \"Keyframes\": [\n";
        for (size_t ki = 0; ki < Tr.Keyframes.size(); ++ki)
        {
            const auto& KF = Tr.Keyframes[ki];
            Out << "        {\n";
            Out << "          \"Time\": " << KF.Time << ",\n";
            Out << "          \"InterpMode\": \"" << KeyInterpModeToString(KF.InterpMode) << "\",\n";
            Out << "          \"Position\": [" << KF.Position.X << ", " << KF.Position.Y << ", " << KF.Position.Z << "],\n";
            Out << "          \"Rotation\": [" << KF.Rotation.Pitch << ", " << KF.Rotation.Yaw << ", " << KF.Rotation.Roll << "],\n";
            Out << "          \"Scale\": [" << KF.Scale.X << ", " << KF.Scale.Y << ", " << KF.Scale.Z << "]\n";
            Out << "        }" << (ki + 1 < Tr.Keyframes.size() ? "," : "") << "\n";
        }
        Out << "      ]\n";
        Out << "    }" << (ti + 1 < Tracks.size() ? "," : "") << "\n";
    }
    Out << "  ],\n";
    Out << "  \"SkeletalTracks\": [\n";
    for (size_t ti = 0; ti < SkeletalTracks.size(); ++ti)
    {
        const auto& Tr = SkeletalTracks[ti];
        Out << "    {\n";
        Out << "      \"TargetNodeId\": " << Tr.TargetNodeId << ",\n";
        Out << "      \"CachedNodeName\": \"" << EscapeJson(Tr.CachedNodeName) << "\",\n";
        Out << "      \"bEnabled\": " << (Tr.bEnabled ? "true" : "false") << ",\n";
        Out << "      \"Sections\": [\n";
        for (size_t si = 0; si < Tr.Sections.size(); ++si)
        {
            const auto& Sec = Tr.Sections[si];
            Out << "        {\n";
            Out << "          \"StartTime\": " << Sec.StartTime << ",\n";
            Out << "          \"EndTime\": " << Sec.EndTime << ",\n";
            Out << "          \"ClipIndex\": " << Sec.ClipIndex << ",\n";
            Out << "          \"PlayRate\": " << Sec.PlayRate << ",\n";
            Out << "          \"bLoop\": " << (Sec.bLoop ? "true" : "false") << ",\n";
            Out << "          \"StartOffset\": " << Sec.StartOffset << "\n";
            Out << "        }" << (si + 1 < Tr.Sections.size() ? "," : "") << "\n";
        }
        Out << "      ]\n";
        Out << "    }" << (ti + 1 < SkeletalTracks.size() ? "," : "") << "\n";
    }
    Out << "  ]\n";
    Out << "}\n";
    Out.close();

    UNICORN_LOG(LogTemp, Display, "已保存动画序列 [%s]: %s (%zu 条轨道, %zu 条骨骼轨道)",
        Name.c_str(), FilePath.c_str(), Tracks.size(), SkeletalTracks.size());
    return true;
}

bool FAnimationSequence::LoadFromFile(const FString& FilePath, const UWorld& World)
{
    std::ifstream In(FilePath, std::ios::binary);
    if (!In.is_open())
    {
        UNICORN_LOG(LogTemp, Warning, "加载动画序列失败，文件不存在: %s", FilePath.c_str());
        return false;
    }
    std::stringstream Buffer;
    Buffer << In.rdbuf();
    const FString Text = Buffer.str();

    FMiniJsonReader R(Text);
    if (!R.Match('{')) return false;

    FString NewName = Name;
    float NewDuration = Duration;
    float NewRate = PlaybackRate;
    bool NewLoop = bLoop;
    TArray<FTransformTrack> NewTracks;
    TArray<FSkeletalAnimTrack> NewSkeletalTracks;

    while (R.Peek() != '}' && R.Peek() != '\0')
    {
        FString Key;
        if (!R.ReadString(Key) || !R.Match(':')) break;

        if (Key == "Name")
        {
            R.ReadString(NewName);
        }
        else if (Key == "Duration")
        {
            double D = 10.0;
            if (R.ReadDouble(D)) NewDuration = std::max(0.1f, static_cast<float>(D));
        }
        else if (Key == "PlaybackRate")
        {
            double D = 1.0;
            if (R.ReadDouble(D)) NewRate = std::clamp(static_cast<float>(D), 0.1f, 8.0f);
        }
        else if (Key == "bLoop")
        {
            R.ReadBool(NewLoop);
        }
        else if (Key == "Tracks" && R.Match('['))
        {
            while (R.Peek() != ']' && R.Peek() != '\0')
            {
                if (!R.Match('{')) break;
                FTransformTrack Tr;
                while (R.Peek() != '}' && R.Peek() != '\0')
                {
                    FString TK;
                    if (!R.ReadString(TK) || !R.Match(':')) break;
                    if (TK == "TargetNodeId")
                    {
                        double IdD = 0.0;
                        if (R.ReadDouble(IdD)) Tr.TargetNodeId = static_cast<uint64>(std::max(0.0, IdD));
                    }
                    else if (TK == "CachedNodeName")
                    {
                        R.ReadString(Tr.CachedNodeName);
                    }
                    else if (TK == "bEnabled")
                    {
                        R.ReadBool(Tr.bEnabled);
                    }
                    else if (TK == "Keyframes" && R.Match('['))
                    {
                        while (R.Peek() != ']' && R.Peek() != '\0')
                        {
                            if (!R.Match('{')) break;
                            FTransformKeyframe KF;
                            while (R.Peek() != '}' && R.Peek() != '\0')
                            {
                                FString KK;
                                if (!R.ReadString(KK) || !R.Match(':')) break;
                                if (KK == "Time")
                                {
                                    double TD = 0.0;
                                    if (R.ReadDouble(TD)) KF.Time = std::max(0.0f, static_cast<float>(TD));
                                }
                                else if (KK == "InterpMode")
                                {
                                    FString MS;
                                    if (R.ReadString(MS)) KF.InterpMode = KeyInterpModeFromString(MS);
                                }
                                else if (KK == "Position")
                                {
                                    R.ReadVec3(KF.Position);
                                }
                                else if (KK == "Rotation")
                                {
                                    R.ReadRotator(KF.Rotation);
                                }
                                else if (KK == "Scale")
                                {
                                    R.ReadVec3(KF.Scale);
                                }
                                else
                                {
                                    R.SkipValue();
                                }
                                R.Match(',');
                            }
                            R.Match('}');
                            Tr.Keyframes.push_back(KF);
                            R.Match(',');
                        }
                        R.Match(']');
                    }
                    else
                    {
                        R.SkipValue();
                    }
                    R.Match(',');
                }
                R.Match('}');
                Tr.SortKeyframes();

                // Match track by TargetNodeId first, then fallback by CachedNodeName
                if (const FSceneNode* ById = World.FindNode(Tr.TargetNodeId))
                {
                    Tr.CachedNodeName = ById->Name;
                }
                else if (!Tr.CachedNodeName.empty())
                {
                    for (const auto& N : World.Nodes)
                    {
                        if (N && N->Name == Tr.CachedNodeName)
                        {
                            Tr.TargetNodeId = N->Id;
                            break;
                        }
                    }
                }
                NewTracks.push_back(std::move(Tr));
                R.Match(',');
            }
            R.Match(']');
        }
        else if (Key == "SkeletalTracks" && R.Match('['))
        {
            while (R.Peek() != ']' && R.Peek() != '\0')
            {
                if (!R.Match('{')) break;
                FSkeletalAnimTrack Tr;
                while (R.Peek() != '}' && R.Peek() != '\0')
                {
                    FString TK;
                    if (!R.ReadString(TK) || !R.Match(':')) break;
                    if (TK == "TargetNodeId")
                    {
                        double IdD = 0.0;
                        if (R.ReadDouble(IdD)) Tr.TargetNodeId = static_cast<uint64>(std::max(0.0, IdD));
                    }
                    else if (TK == "CachedNodeName") R.ReadString(Tr.CachedNodeName);
                    else if (TK == "bEnabled") R.ReadBool(Tr.bEnabled);
                    else if (TK == "Sections" && R.Match('['))
                    {
                        while (R.Peek() != ']' && R.Peek() != '\0')
                        {
                            if (!R.Match('{')) break;
                            FSkeletalAnimSection Sec;
                            while (R.Peek() != '}' && R.Peek() != '\0')
                            {
                                FString SK;
                                if (!R.ReadString(SK) || !R.Match(':')) break;
                                double D = 0.0;
                                if (SK == "StartTime" && R.ReadDouble(D)) Sec.StartTime = std::max(0.0f, static_cast<float>(D));
                                else if (SK == "EndTime" && R.ReadDouble(D)) Sec.EndTime = std::max(0.0f, static_cast<float>(D));
                                else if (SK == "ClipIndex" && R.ReadDouble(D)) Sec.ClipIndex = static_cast<uint32>(std::max(0.0, D));
                                else if (SK == "PlayRate" && R.ReadDouble(D)) Sec.PlayRate = std::clamp(static_cast<float>(D), 0.0f, 8.0f);
                                else if (SK == "bLoop") R.ReadBool(Sec.bLoop);
                                else if (SK == "StartOffset" && R.ReadDouble(D)) Sec.StartOffset = std::max(0.0f, static_cast<float>(D));
                                else R.SkipValue();
                                R.Match(',');
                            }
                            R.Match('}');
                            Tr.Sections.push_back(Sec);
                            R.Match(',');
                        }
                        R.Match(']');
                    }
                    else R.SkipValue();
                    R.Match(',');
                }
                R.Match('}');
                Tr.SortSections();

                if (const FSceneNode* ById = World.FindNode(Tr.TargetNodeId))
                {
                    Tr.CachedNodeName = ById->Name;
                }
                else if (!Tr.CachedNodeName.empty())
                {
                    for (const auto& N : World.Nodes)
                    {
                        if (N && N->Name == Tr.CachedNodeName)
                        {
                            Tr.TargetNodeId = N->Id;
                            break;
                        }
                    }
                }
                NewSkeletalTracks.push_back(std::move(Tr));
                R.Match(',');
            }
            R.Match(']');
        }
        else
        {
            R.SkipValue();
        }
        R.Match(',');
    }

    Name = NewName;
    Duration = NewDuration;
    PlaybackRate = NewRate;
    bLoop = NewLoop;
    CurrentTime = std::clamp(CurrentTime, 0.0f, Duration);
    Tracks = std::move(NewTracks);
    SkeletalTracks = std::move(NewSkeletalTracks);

    UNICORN_LOG(LogTemp, Display, "已加载动画序列 [%s]: %s (%zu 条轨道, %zu 条骨骼轨道)",
        Name.c_str(), FilePath.c_str(), Tracks.size(), SkeletalTracks.size());
    return true;
}
