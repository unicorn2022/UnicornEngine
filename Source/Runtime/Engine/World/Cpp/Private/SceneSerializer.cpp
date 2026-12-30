#include "World.h"
#include "AssetArchive.h"
#include "AssetImporter.h"
#include "Misc/Paths.h"

#include <algorithm>
#include <cctype>
#include <cstdlib>
#include <filesystem>
#include <fstream>
#include <sstream>

namespace
{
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

    const char* NodeTypeToString(ESceneNodeType T)
    {
        switch (T)
        {
        case ESceneNodeType::Folder:           return "Folder";
        case ESceneNodeType::Camera:           return "Camera";
        case ESceneNodeType::DirectionalLight: return "DirectionalLight";
        case ESceneNodeType::PointLight:       return "PointLight";
        case ESceneNodeType::StaticMesh:       return "StaticMesh";
        case ESceneNodeType::PostProcessAndGI: return "PostProcessAndGI";
        case ESceneNodeType::SkyAtmosphere:    return "SkyAtmosphere";
        case ESceneNodeType::ParticleEmitter:  return "ParticleEmitter";
        case ESceneNodeType::Billboard:        return "Billboard";
        case ESceneNodeType::Decal:            return "Decal";
        case ESceneNodeType::TranslucentMesh:  return "TranslucentMesh";
        case ESceneNodeType::SkeletalMesh:     return "SkeletalMesh";
        case ESceneNodeType::Vegetation:       return "Vegetation";
        default:                               return "Folder";
        }
    }

    ESceneNodeType NodeTypeFromString(const FString& S)
    {
        if (S == "Camera")           return ESceneNodeType::Camera;
        if (S == "DirectionalLight") return ESceneNodeType::DirectionalLight;
        if (S == "PointLight")       return ESceneNodeType::PointLight;
        if (S == "StaticMesh")       return ESceneNodeType::StaticMesh;
        if (S == "PostProcessAndGI") return ESceneNodeType::PostProcessAndGI;
        if (S == "SkyAtmosphere")    return ESceneNodeType::SkyAtmosphere;
        if (S == "ParticleEmitter")  return ESceneNodeType::ParticleEmitter;
        if (S == "Billboard")        return ESceneNodeType::Billboard;
        if (S == "Decal")            return ESceneNodeType::Decal;
        if (S == "TranslucentMesh")  return ESceneNodeType::TranslucentMesh;
        if (S == "SkeletalMesh")     return ESceneNodeType::SkeletalMesh;
        if (S == "Vegetation")       return ESceneNodeType::Vegetation;
        return ESceneNodeType::Folder;
    }

    const char* SkelAnimModeToString(ESkeletalAnimMode M)
    {
        switch (M)
        {
        case ESkeletalAnimMode::Sequencer:    return "Sequencer";
        case ESkeletalAnimMode::StateMachine: return "StateMachine";
        default:                              return "SingleClip";
        }
    }

    ESkeletalAnimMode SkelAnimModeFromString(const FString& S)
    {
        if (S == "Sequencer")    return ESkeletalAnimMode::Sequencer;
        if (S == "StateMachine") return ESkeletalAnimMode::StateMachine;
        return ESkeletalAnimMode::SingleClip;
    }

    void WriteVec3(std::ofstream& Out, const FVector& V)
    {
        Out << "[" << V.X << ", " << V.Y << ", " << V.Z << "]";
    }

    void WriteVec2(std::ofstream& Out, const FVector2D& V)
    {
        Out << "[" << V.X << ", " << V.Y << "]";
    }

    void WriteRot(std::ofstream& Out, const FRotator& R)
    {
        Out << "[" << R.Pitch << ", " << R.Yaw << ", " << R.Roll << "]";
    }

    void WriteCamera(std::ofstream& Out, const FCameraState& C, const char* Indent)
    {
        Out << "{\n";
        Out << Indent << "  \"Position\": "; WriteVec3(Out, C.Position); Out << ",\n";
        Out << Indent << "  \"YawDeg\": " << C.YawDeg << ",\n";
        Out << Indent << "  \"PitchDeg\": " << C.PitchDeg << ",\n";
        Out << Indent << "  \"FovDeg\": " << C.FovDeg << ",\n";
        Out << Indent << "  \"NearZ\": " << C.NearZ << ",\n";
        Out << Indent << "  \"FarZ\": " << C.FarZ << ",\n";
        Out << Indent << "  \"MoveSpeed\": " << C.MoveSpeed << "\n";
        Out << Indent << "}";
    }

    class FSceneJsonReader
    {
    public:
        explicit FSceneJsonReader(const FString& InText) : Text(InText) {}

        void SkipWS()
        {
            while (Pos < Text.size() && std::isspace(static_cast<unsigned char>(Text[Pos]))) ++Pos;
        }

        char Peek() { SkipWS(); return (Pos < Text.size()) ? Text[Pos] : '\0'; }

        bool Match(char C)
        {
            SkipWS();
            if (Pos < Text.size() && Text[Pos] == C) { ++Pos; return true; }
            return false;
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
            double X = 0, Y = 0, Z = 0;
            if (!ReadDouble(X) || !Match(',') || !ReadDouble(Y) || !Match(',') || !ReadDouble(Z) || !Match(']'))
                return false;
            Out = FVector(static_cast<float>(X), static_cast<float>(Y), static_cast<float>(Z));
            return true;
        }

        bool ReadVec2(FVector2D& Out)
        {
            if (!Match('[')) return false;
            double X = 0, Y = 0;
            if (!ReadDouble(X) || !Match(',') || !ReadDouble(Y) || !Match(']'))
                return false;
            Out = FVector2D(static_cast<float>(X), static_cast<float>(Y));
            return true;
        }

        bool ReadRot(FRotator& Out)
        {
            if (!Match('[')) return false;
            double P = 0, Y = 0, R = 0;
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

        bool ReadCamera(FCameraState& C)
        {
            if (!Match('{')) return false;
            while (Peek() != '}' && Peek() != '\0')
            {
                FString K;
                if (!ReadString(K) || !Match(':')) break;
                double D = 0;
                if (K == "Position") ReadVec3(C.Position);
                else if (K == "YawDeg" && ReadDouble(D)) C.YawDeg = static_cast<float>(D);
                else if (K == "PitchDeg" && ReadDouble(D)) C.PitchDeg = static_cast<float>(D);
                else if (K == "FovDeg" && ReadDouble(D)) C.FovDeg = static_cast<float>(D);
                else if (K == "NearZ" && ReadDouble(D)) C.NearZ = static_cast<float>(D);
                else if (K == "FarZ" && ReadDouble(D)) C.FarZ = static_cast<float>(D);
                else if (K == "MoveSpeed" && ReadDouble(D)) C.MoveSpeed = std::max(static_cast<float>(D), FCameraState::MinMoveSpeed);
                else SkipValue();
                Match(',');
            }
            return Match('}');
        }

    private:
        const FString& Text;
        size_t Pos = 0;
    };
}

bool UWorld::SaveSceneToFile(const FString& FilePath, bool bUpdateActivePaths, const FString& ExportCacheDir)
{
    const std::filesystem::path ScenePathObj(FilePath);
    if (ScenePathObj.has_parent_path())
    {
        std::error_code EC;
        std::filesystem::create_directories(ScenePathObj.parent_path(), EC);
    }

    const std::filesystem::path SceneDirObj = ScenePathObj.has_parent_path()
        ? ScenePathObj.parent_path()
        : std::filesystem::current_path();
    const std::filesystem::path OrigSceneDir = !SceneDirectory.empty()
        ? std::filesystem::path(SceneDirectory)
        : std::filesystem::current_path();

    auto RebasePath = [&](const FString& RawPath) -> FString
    {
        if (RawPath.empty()) return "";
        std::filesystem::path P(RawPath);
        if (!P.is_absolute())
        {
            P = OrigSceneDir / P;
        }
        std::error_code NormEc;
        std::filesystem::path Abs = std::filesystem::weakly_canonical(P, NormEc);
        if (NormEc)
        {
            std::error_code AbsEc2;
            Abs = std::filesystem::absolute(P, AbsEc2);
            if (AbsEc2) Abs = P;
        }
        std::error_code RelEc2;
        const std::filesystem::path Rel = std::filesystem::relative(Abs, SceneDirObj, RelEc2);
        return (!RelEc2 && !Rel.empty()) ? Rel.generic_string() : Abs.generic_string();
    };

    std::error_code AbsEc;
    const std::filesystem::path AbsModel = std::filesystem::absolute(std::filesystem::path(LoadedModelPath), AbsEc);
    const std::filesystem::path SrcModel = AbsEc ? std::filesystem::path(LoadedModelPath) : AbsModel;

    std::error_code RelEc;
    std::filesystem::path RelModel = std::filesystem::relative(SrcModel, SceneDirObj, RelEc);
    const FString ModelRelStr = (!RelEc && !RelModel.empty())
        ? RelModel.generic_string()
        : SrcModel.generic_string();

    std::ofstream Out(ScenePathObj, std::ios::binary | std::ios::trunc);
    if (!Out.is_open())
    {
        UNICORN_LOG(LogTemp, Error, "保存场景失败，无法写入文件: %s", FilePath.c_str());
        return false;
    }

    const FString SceneName = ScenePathObj.stem().string();
    Out << "{\n";
    Out << "  \"SceneVersion\": 1,\n";
    Out << "  \"Name\": \"" << EscapeJson(SceneName) << "\",\n";
    Out << "  \"ModelRelativePath\": \"" << EscapeJson(ModelRelStr) << "\",\n";
    const FString& RootBgm = !DefaultBgmRelativePath.empty() ? DefaultBgmRelativePath : BgmRelativePath;
    if (!RootBgm.empty())
    {
        Out << "  \"BgmRelativePath\": \"" << EscapeJson(RebasePath(RootBgm)) << "\",\n";
    }
    if (!ExportCacheDir.empty())
    {
        Out << "  \"AssetCacheDir\": \"" << EscapeJson(std::filesystem::path(ExportCacheDir).generic_string()) << "\",\n";
    }
    Out << "  \"RequestedInstances\": " << RequestedInstances << ",\n";
    Out << "  \"RequestedLights\": " << RequestedLights << ",\n";
    Out << "  \"PointLightIntensityScale\": " << PointLightIntensityScale << ",\n";
    Out << "  \"bEnablePointLights\": " << (bEnablePointLights ? "true" : "false") << ",\n";
    Out << "  \"Camera\": "; WriteCamera(Out, Camera, "  "); Out << ",\n";
    Out << "  \"DefaultCamera\": "; WriteCamera(Out, DefaultCamera, "  "); Out << ",\n";

    // Nodes
    Out << "  \"Nodes\": [\n";
    for (size_t i = 0; i < Nodes.size(); ++i)
    {
        const auto& N = Nodes[i];
        if (!N) continue;
        Out << "    {\n";
        Out << "      \"Id\": " << N->Id << ",\n";
        Out << "      \"ParentId\": " << N->ParentId << ",\n";
        Out << "      \"Name\": \"" << EscapeJson(N->Name) << "\",\n";
        Out << "      \"Type\": \"" << NodeTypeToString(N->Type) << "\",\n";
        Out << "      \"bEnabled\": " << (N->bEnabled ? "true" : "false") << ",\n";
        Out << "      \"bRemovable\": " << (N->bRemovable ? "true" : "false") << ",\n";
        Out << "      \"Transform\": {\n";
        Out << "        \"Position\": "; WriteVec3(Out, N->Transform.Position); Out << ",\n";
        Out << "        \"Rotation\": "; WriteRot(Out, N->Transform.Rotation); Out << ",\n";
        Out << "        \"Scale\": ";    WriteVec3(Out, N->Transform.Scale); Out << "\n";
        Out << "      },\n";
        Out << "      \"Payload\": {\n";
        Out << "        \"LightColor\": "; WriteVec3(Out, N->LightColor); Out << ",\n";
        Out << "        \"LightIntensity\": " << N->LightIntensity << ",\n";
        Out << "        \"LightRadius\": " << N->LightRadius << ",\n";
        Out << "        \"bCastShadow\": " << (N->bCastShadow ? "true" : "false") << ",\n";
        Out << "        \"PrimitiveIndex\": " << N->PrimitiveIndex << ",\n";
        Out << "        \"CloudCoverage\": " << N->CloudCoverage << ",\n";
        Out << "        \"CloudDensity\": " << N->CloudDensity << ",\n";
        Out << "        \"WindSpeed\": " << N->WindSpeed << ",\n";
        Out << "        \"AerialFogDensity\": " << N->AerialFogDensity << ",\n";
        Out << "        \"ParticleSpawnExtent\": "; WriteVec3(Out, N->ParticleSpawnExtent); Out << ",\n";
        Out << "        \"ParticleColorA\": "; WriteVec3(Out, N->ParticleColorA); Out << ",\n";
        Out << "        \"ParticleColorB\": "; WriteVec3(Out, N->ParticleColorB); Out << ",\n";
        Out << "        \"ParticleCount\": " << N->ParticleCount << ",\n";
        Out << "        \"ParticleEmission\": " << N->ParticleEmission << ",\n";
        Out << "        \"ParticleSizeScale\": " << N->ParticleSizeScale << ",\n";
        Out << "        \"ParticleSimSpeed\": " << N->ParticleSimSpeed << ",\n";
        Out << "        \"ParticleSoftFadeCm\": " << N->ParticleSoftFadeCm << ",\n";
        Out << "        \"ParticleStyle\": " << static_cast<uint32>(N->ParticleStyle) << ",\n";
        Out << "        \"BillboardColor\": "; WriteVec3(Out, N->BillboardColor); Out << ",\n";
        Out << "        \"BillboardIntensity\": " << N->BillboardIntensity << ",\n";
        Out << "        \"BillboardSize\": "; WriteVec2(Out, N->BillboardSize); Out << ",\n";
        Out << "        \"BillboardStyle\": " << static_cast<uint32>(N->BillboardStyle) << ",\n";
        Out << "        \"BillboardSoftFadeCm\": " << N->BillboardSoftFadeCm << ",\n";
        Out << "        \"DecalHalfExtents\": "; WriteVec3(Out, N->DecalHalfExtents); Out << ",\n";
        Out << "        \"DecalColor\": "; WriteVec3(Out, N->DecalColor); Out << ",\n";
        Out << "        \"DecalOpacity\": " << N->DecalOpacity << ",\n";
        Out << "        \"DecalRoughness\": " << N->DecalRoughness << ",\n";
        Out << "        \"DecalMetallic\": " << N->DecalMetallic << ",\n";
        Out << "        \"DecalStyle\": " << static_cast<uint32>(N->DecalStyle) << ",\n";
        Out << "        \"DecalBlendMode\": " << static_cast<uint32>(N->DecalBlendMode) << ",\n";
        Out << "        \"DecalSortOrder\": " << N->DecalSortOrder << ",\n";
        Out << "        \"DecalAlbedoTexturePath\": \"" << EscapeJson(RebasePath(N->DecalAlbedoTexturePath)) << "\",\n";
        Out << "        \"TranslucentColor\": "; WriteVec3(Out, N->TranslucentColor); Out << ",\n";
        Out << "        \"TranslucentOpacity\": " << N->TranslucentOpacity << ",\n";
        Out << "        \"TranslucentRoughness\": " << N->TranslucentRoughness << ",\n";
        Out << "        \"TranslucentIOR\": " << N->TranslucentIOR << ",\n";
        Out << "        \"TranslucentEmissive\": " << N->TranslucentEmissive << ",\n";
        Out << "        \"TranslucentShape\": " << static_cast<uint32>(N->TranslucentShape) << ",\n";
        Out << "        \"SkelColor\": "; WriteVec3(Out, N->SkelColor); Out << ",\n";
        Out << "        \"SkelMetallic\": " << N->SkelMetallic << ",\n";
        Out << "        \"SkelRoughness\": " << N->SkelRoughness << ",\n";
        Out << "        \"SkelAnimSpeed\": " << N->SkelAnimSpeed << ",\n";
        Out << "        \"SkelAnimClip\": " << static_cast<uint32>(N->SkelAnimClip) << ",\n";
        if (!N->SkelModelRelativePath.empty())
        {
            Out << "        \"SkelModelRelativePath\": \"" << EscapeJson(RebasePath(N->SkelModelRelativePath)) << "\",\n";
        }
        Out << "        \"SkelClipIndex\": " << N->SkelClipIndex << ",\n";
        Out << "        \"SkelAnimMode\": \"" << SkelAnimModeToString(N->SkelAnimMode) << "\",\n";
        if (N->Type == ESceneNodeType::SkeletalMesh && !N->SkelStateMachine.States.empty())
        {
            const auto& SM = N->SkelStateMachine;
            Out << "        \"SkelStateMachine\": {\n";
            Out << "          \"EntryState\": " << SM.EntryState << ",\n";
            Out << "          \"FloatParams\": [\n";
            for (size_t pi = 0; pi < SM.FloatParams.size(); ++pi)
            {
                const auto& P = SM.FloatParams[pi];
                Out << "            { \"Name\": \"" << EscapeJson(P.Name) << "\", \"Value\": " << P.Value
                    << ", \"MinValue\": " << P.MinValue << ", \"MaxValue\": " << P.MaxValue << " }"
                    << (pi + 1 < SM.FloatParams.size() ? "," : "") << "\n";
            }
            Out << "          ],\n";
            Out << "          \"States\": [\n";
            for (size_t si = 0; si < SM.States.size(); ++si)
            {
                const auto& S = SM.States[si];
                Out << "            { \"Name\": \"" << EscapeJson(S.Name) << "\", \"ClipIndex\": " << S.ClipIndex
                    << ", \"PlayRate\": " << S.PlayRate << ", \"bLoop\": " << (S.bLoop ? "true" : "false")
                    << ", \"EditorPos\": "; WriteVec2(Out, S.EditorPos); Out << " }"
                    << (si + 1 < SM.States.size() ? "," : "") << "\n";
            }
            Out << "          ],\n";
            Out << "          \"Transitions\": [\n";
            for (size_t tri = 0; tri < SM.Transitions.size(); ++tri)
            {
                const auto& T = SM.Transitions[tri];
                Out << "            { \"FromState\": " << T.FromState << ", \"ToState\": " << T.ToState
                    << ", \"ParamName\": \"" << EscapeJson(T.ParamName) << "\", \"Op\": \"" << AnimCompareOpToString(T.Op)
                    << "\", \"Threshold\": " << T.Threshold << ", \"BlendDuration\": " << T.BlendDuration << " }"
                    << (tri + 1 < SM.Transitions.size() ? "," : "") << "\n";
            }
            Out << "          ]\n";
            Out << "        },\n";
        }
        Out << "        \"bIsFoliage\": " << (N->bIsFoliage ? "true" : "false") << ",\n";
        Out << "        \"VegBaseColor\": "; WriteVec3(Out, N->VegBaseColor); Out << ",\n";
        Out << "        \"VegTipColor\": "; WriteVec3(Out, N->VegTipColor); Out << ",\n";
        Out << "        \"VegWindStrength\": " << N->VegWindStrength << ",\n";
        Out << "        \"VegWindSpeed\": " << N->VegWindSpeed << ",\n";
        Out << "        \"VegRoughness\": " << N->VegRoughness << "\n";
        Out << "      }\n";
        Out << "    }" << (i + 1 < Nodes.size() ? "," : "") << "\n";
    }
    Out << "  ],\n";

    // Sync active sequence into library and write both legacy AnimationSequence & full AnimationSequences array
    const_cast<UWorld*>(this)->SyncActiveSequenceToList();
    auto WriteSequenceJson = [&](const FAnimationSequence& Seq, const char* BaseIndent)
    {
        const FString Ind = BaseIndent;
        Out << Ind << "{\n";
        Out << Ind << "  \"Name\": \"" << EscapeJson(Seq.Name) << "\",\n";
        if (!Seq.BgmRelativePath.empty())
        {
            Out << Ind << "  \"BgmRelativePath\": \"" << EscapeJson(RebasePath(Seq.BgmRelativePath)) << "\",\n";
        }
        Out << Ind << "  \"Duration\": " << Seq.Duration << ",\n";
        Out << Ind << "  \"PlaybackRate\": " << Seq.PlaybackRate << ",\n";
        Out << Ind << "  \"bLoop\": " << (Seq.bLoop ? "true" : "false") << ",\n";
        Out << Ind << "  \"bPlaying\": " << (Seq.bPlaying ? "true" : "false") << ",\n";
        Out << Ind << "  \"Tracks\": [\n";
        for (size_t ti = 0; ti < Seq.Tracks.size(); ++ti)
        {
            const auto& Tr = Seq.Tracks[ti];
            Out << Ind << "    {\n";
            Out << Ind << "      \"TargetNodeId\": " << Tr.TargetNodeId << ",\n";
            Out << Ind << "      \"CachedNodeName\": \"" << EscapeJson(Tr.CachedNodeName) << "\",\n";
            Out << Ind << "      \"bEnabled\": " << (Tr.bEnabled ? "true" : "false") << ",\n";
            Out << Ind << "      \"Keyframes\": [\n";
            for (size_t ki = 0; ki < Tr.Keyframes.size(); ++ki)
            {
                const auto& KF = Tr.Keyframes[ki];
                Out << Ind << "        {\n";
                Out << Ind << "          \"Time\": " << KF.Time << ",\n";
                Out << Ind << "          \"InterpMode\": \"" << KeyInterpModeToString(KF.InterpMode) << "\",\n";
                Out << Ind << "          \"Position\": "; WriteVec3(Out, KF.Position); Out << ",\n";
                Out << Ind << "          \"Rotation\": "; WriteRot(Out, KF.Rotation); Out << ",\n";
                Out << Ind << "          \"Scale\": ";    WriteVec3(Out, KF.Scale); Out << "\n";
                Out << Ind << "        }" << (ki + 1 < Tr.Keyframes.size() ? "," : "") << "\n";
            }
            Out << Ind << "      ]\n";
            Out << Ind << "    }" << (ti + 1 < Seq.Tracks.size() ? "," : "") << "\n";
        }
        Out << Ind << "  ],\n";
        Out << Ind << "  \"SkeletalTracks\": [\n";
        for (size_t ti = 0; ti < Seq.SkeletalTracks.size(); ++ti)
        {
            const auto& Tr = Seq.SkeletalTracks[ti];
            Out << Ind << "    {\n";
            Out << Ind << "      \"TargetNodeId\": " << Tr.TargetNodeId << ",\n";
            Out << Ind << "      \"CachedNodeName\": \"" << EscapeJson(Tr.CachedNodeName) << "\",\n";
            Out << Ind << "      \"bEnabled\": " << (Tr.bEnabled ? "true" : "false") << ",\n";
            Out << Ind << "      \"Sections\": [\n";
            for (size_t si = 0; si < Tr.Sections.size(); ++si)
            {
                const auto& Sec = Tr.Sections[si];
                Out << Ind << "        {\n";
                Out << Ind << "          \"StartTime\": " << Sec.StartTime << ",\n";
                Out << Ind << "          \"EndTime\": " << Sec.EndTime << ",\n";
                Out << Ind << "          \"ClipIndex\": " << Sec.ClipIndex << ",\n";
                Out << Ind << "          \"PlayRate\": " << Sec.PlayRate << ",\n";
                Out << Ind << "          \"bLoop\": " << (Sec.bLoop ? "true" : "false") << ",\n";
                Out << Ind << "          \"StartOffset\": " << Sec.StartOffset << "\n";
                Out << Ind << "        }" << (si + 1 < Tr.Sections.size() ? "," : "") << "\n";
            }
            Out << Ind << "      ]\n";
            Out << Ind << "    }" << (ti + 1 < Seq.SkeletalTracks.size() ? "," : "") << "\n";
        }
        Out << Ind << "  ]\n";
        Out << Ind << "}";
    };

    Out << "  \"ActiveSequenceIndex\": " << ActiveSequenceIndex << ",\n";
    Out << "  \"AnimationSequence\": ";
    WriteSequenceJson(AnimationSequence, "  ");
    Out << ",\n";
    Out << "  \"AnimationSequences\": [\n";
    for (size_t si = 0; si < AnimationSequences.size(); ++si)
    {
        WriteSequenceJson(AnimationSequences[si], "    ");
        Out << (si + 1 < AnimationSequences.size() ? "," : "") << "\n";
    }
    Out << "  ]\n";
    Out << "}\n";
    Out.close();

    if (bUpdateActivePaths)
    {
        SceneFilePath = ScenePathObj.generic_string();
        SceneDirectory = SceneDirObj.generic_string();
    }
    UNICORN_LOG(LogTemp, Display, "已保存场景 [.uscene]: %s (节点=%zu, 轨道=%zu, 骨骼轨道=%zu)",
        FilePath.c_str(), Nodes.size(), AnimationSequence.Tracks.size(), AnimationSequence.SkeletalTracks.size());
    return true;
}

bool UWorld::PrepareSceneFromFileCPU(const FString& FilePath, FSceneImportProgress* Progress)
{
    if (Progress)
    {
        Progress->BeginStage(
            ESceneImportStage::ParsingScene,
            1,
            "",
            std::filesystem::path(FilePath).filename().string());
        if (Progress->IsCancelled())
        {
            return false;
        }
    }

    std::ifstream In(FilePath, std::ios::binary);
    if (!In.is_open())
    {
        UNICORN_LOG(LogTemp, Error, "加载场景失败，无法打开文件: %s", FilePath.c_str());
        return false;
    }
    std::stringstream Buf;
    Buf << In.rdbuf();
    const FString Text = Buf.str();

    FSceneJsonReader R(Text);
    if (!R.Match('{')) return false;

    FString ModelRelPath;
    FString LoadedBgmRelPath;
    FString ExplicitCacheDir;
    uint32 ReqInst = 1;
    uint32 ReqLights = 16;
    float LightScale = 1.0f;
    bool bEnLights = true;
    FCameraState LoadedCam;
    FCameraState LoadedDefCam;
    bool bHasCam = false;
    bool bHasDefCam = false;
    TArray<TSharedPtr<FSceneNode>> LoadedNodes;
    FAnimationSequence LoadedSeq;
    TArray<FAnimationSequence> LoadedSeqs;
    int32 LoadedActiveSeqIdx = 0;
    bool bHasSeq = false;

    auto ReadSequenceJson = [&](FAnimationSequence& OutSeq)
    {
        double SD = 0;
        while (R.Peek() != '}' && R.Peek() != '\0')
        {
            FString SK;
            if (!R.ReadString(SK) || !R.Match(':')) break;
            if (SK == "Name") R.ReadString(OutSeq.Name);
            else if (SK == "BgmRelativePath") R.ReadString(OutSeq.BgmRelativePath);
            else if (SK == "Duration" && R.ReadDouble(SD)) OutSeq.Duration = std::max(0.1f, static_cast<float>(SD));
            else if (SK == "PlaybackRate" && R.ReadDouble(SD)) OutSeq.PlaybackRate = std::clamp(static_cast<float>(SD), 0.1f, 8.0f);
            else if (SK == "bLoop") R.ReadBool(OutSeq.bLoop);
            else if (SK == "bPlaying") R.ReadBool(OutSeq.bPlaying);
            else if (SK == "Tracks" && R.Match('['))
            {
                while (R.Peek() != ']' && R.Peek() != '\0')
                {
                    if (!R.Match('{')) break;
                    FTransformTrack Tr;
                    while (R.Peek() != '}' && R.Peek() != '\0')
                    {
                        FString TK;
                        if (!R.ReadString(TK) || !R.Match(':')) break;
                        if (TK == "TargetNodeId" && R.ReadDouble(SD)) Tr.TargetNodeId = static_cast<uint64>(std::max(0.0, SD));
                        else if (TK == "CachedNodeName") R.ReadString(Tr.CachedNodeName);
                        else if (TK == "bEnabled") R.ReadBool(Tr.bEnabled);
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
                                    if (KK == "Time" && R.ReadDouble(SD)) KF.Time = std::max(0.0f, static_cast<float>(SD));
                                    else if (KK == "InterpMode") { FString MS; if (R.ReadString(MS)) KF.InterpMode = KeyInterpModeFromString(MS); }
                                    else if (KK == "Position") R.ReadVec3(KF.Position);
                                    else if (KK == "Rotation") R.ReadRot(KF.Rotation);
                                    else if (KK == "Scale") R.ReadVec3(KF.Scale);
                                    else R.SkipValue();
                                    R.Match(',');
                                }
                                R.Match('}');
                                Tr.Keyframes.push_back(KF);
                                R.Match(',');
                            }
                            R.Match(']');
                        }
                        else R.SkipValue();
                        R.Match(',');
                    }
                    R.Match('}');
                    Tr.SortKeyframes();
                    OutSeq.Tracks.push_back(std::move(Tr));
                    R.Match(',');
                }
                R.Match(']');
            }
            else if (SK == "SkeletalTracks" && R.Match('['))
            {
                while (R.Peek() != ']' && R.Peek() != '\0')
                {
                    if (!R.Match('{')) break;
                    FSkeletalAnimTrack Tr;
                    while (R.Peek() != '}' && R.Peek() != '\0')
                    {
                        FString TK;
                        if (!R.ReadString(TK) || !R.Match(':')) break;
                        if (TK == "TargetNodeId" && R.ReadDouble(SD)) Tr.TargetNodeId = static_cast<uint64>(std::max(0.0, SD));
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
                                    FString SCK;
                                    if (!R.ReadString(SCK) || !R.Match(':')) break;
                                    if (SCK == "StartTime" && R.ReadDouble(SD)) Sec.StartTime = std::max(0.0f, static_cast<float>(SD));
                                    else if (SCK == "EndTime" && R.ReadDouble(SD)) Sec.EndTime = std::max(0.0f, static_cast<float>(SD));
                                    else if (SCK == "ClipIndex" && R.ReadDouble(SD)) Sec.ClipIndex = static_cast<uint32>(std::max(0.0, SD));
                                    else if (SCK == "PlayRate" && R.ReadDouble(SD)) Sec.PlayRate = std::clamp(static_cast<float>(SD), 0.0f, 8.0f);
                                    else if (SCK == "bLoop") R.ReadBool(Sec.bLoop);
                                    else if (SCK == "StartOffset" && R.ReadDouble(SD)) Sec.StartOffset = std::max(0.0f, static_cast<float>(SD));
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
                    OutSeq.SkeletalTracks.push_back(std::move(Tr));
                    R.Match(',');
                }
                R.Match(']');
            }
            else R.SkipValue();
            R.Match(',');
        }
        R.Match('}');
    };

    while (R.Peek() != '}' && R.Peek() != '\0')
    {
        FString Key;
        if (!R.ReadString(Key) || !R.Match(':')) break;
        double D = 0;

        if (Key == "ModelRelativePath") R.ReadString(ModelRelPath);
        else if (Key == "BgmRelativePath") R.ReadString(LoadedBgmRelPath);
        else if (Key == "AssetCacheDir") R.ReadString(ExplicitCacheDir);
        else if (Key == "RequestedInstances" && R.ReadDouble(D)) ReqInst = static_cast<uint32>(std::max(1.0, D));
        else if (Key == "RequestedLights" && R.ReadDouble(D)) ReqLights = static_cast<uint32>(std::clamp(D, 0.0, 1024.0));
        else if (Key == "PointLightIntensityScale" && R.ReadDouble(D)) LightScale = static_cast<float>(D);
        else if (Key == "bEnablePointLights") R.ReadBool(bEnLights);
        else if (Key == "Camera") bHasCam = R.ReadCamera(LoadedCam);
        else if (Key == "DefaultCamera") bHasDefCam = R.ReadCamera(LoadedDefCam);
        else if (Key == "Nodes" && R.Match('['))
        {
            while (R.Peek() != ']' && R.Peek() != '\0')
            {
                if (!R.Match('{')) break;
                auto N = std::make_shared<FSceneNode>();
                while (R.Peek() != '}' && R.Peek() != '\0')
                {
                    FString NK;
                    if (!R.ReadString(NK) || !R.Match(':')) break;
                    if (NK == "Id" && R.ReadDouble(D)) N->Id = static_cast<uint64>(std::max(0.0, D));
                    else if (NK == "ParentId" && R.ReadDouble(D)) N->ParentId = static_cast<uint64>(std::max(0.0, D));
                    else if (NK == "Name") R.ReadString(N->Name);
                    else if (NK == "Type") { FString TS; if (R.ReadString(TS)) N->Type = NodeTypeFromString(TS); }
                    else if (NK == "bEnabled") R.ReadBool(N->bEnabled);
                    else if (NK == "bRemovable") R.ReadBool(N->bRemovable);
                    else if (NK == "Transform" && R.Match('{'))
                    {
                        while (R.Peek() != '}' && R.Peek() != '\0')
                        {
                            FString TK;
                            if (!R.ReadString(TK) || !R.Match(':')) break;
                            if (TK == "Position") R.ReadVec3(N->Transform.Position);
                            else if (TK == "Rotation") R.ReadRot(N->Transform.Rotation);
                            else if (TK == "Scale") R.ReadVec3(N->Transform.Scale);
                            else R.SkipValue();
                            R.Match(',');
                        }
                        R.Match('}');
                    }
                    else if (NK == "Payload" && R.Match('{'))
                    {
                        while (R.Peek() != '}' && R.Peek() != '\0')
                        {
                            FString PK;
                            if (!R.ReadString(PK) || !R.Match(':')) break;
                            if (PK == "LightColor") R.ReadVec3(N->LightColor);
                            else if (PK == "LightIntensity" && R.ReadDouble(D)) N->LightIntensity = static_cast<float>(D);
                            else if (PK == "LightRadius" && R.ReadDouble(D)) N->LightRadius = static_cast<float>(D);
                            else if (PK == "bCastShadow") R.ReadBool(N->bCastShadow);
                            else if (PK == "PrimitiveIndex" && R.ReadDouble(D)) N->PrimitiveIndex = static_cast<int32>(D);
                            else if (PK == "CloudCoverage" && R.ReadDouble(D)) N->CloudCoverage = static_cast<float>(D);
                            else if (PK == "CloudDensity" && R.ReadDouble(D)) N->CloudDensity = static_cast<float>(D);
                            else if (PK == "WindSpeed" && R.ReadDouble(D)) N->WindSpeed = static_cast<float>(D);
                            else if (PK == "AerialFogDensity" && R.ReadDouble(D)) N->AerialFogDensity = static_cast<float>(D);
                            else if (PK == "ParticleSpawnExtent") R.ReadVec3(N->ParticleSpawnExtent);
                            else if (PK == "ParticleColorA") R.ReadVec3(N->ParticleColorA);
                            else if (PK == "ParticleColorB") R.ReadVec3(N->ParticleColorB);
                            else if (PK == "ParticleCount" && R.ReadDouble(D)) N->ParticleCount = static_cast<uint32>(std::max(0.0, D));
                            else if (PK == "ParticleEmission" && R.ReadDouble(D)) N->ParticleEmission = static_cast<float>(D);
                            else if (PK == "ParticleSizeScale" && R.ReadDouble(D)) N->ParticleSizeScale = static_cast<float>(D);
                            else if (PK == "ParticleSimSpeed" && R.ReadDouble(D)) N->ParticleSimSpeed = static_cast<float>(D);
                            else if (PK == "ParticleSoftFadeCm" && R.ReadDouble(D)) N->ParticleSoftFadeCm = static_cast<float>(D);
                            else if (PK == "ParticleStyle" && R.ReadDouble(D)) N->ParticleStyle = static_cast<EParticleEmitterStyle>(std::clamp(static_cast<int>(D), 0, 4));
                            else if (PK == "BillboardColor") R.ReadVec3(N->BillboardColor);
                            else if (PK == "BillboardIntensity" && R.ReadDouble(D)) N->BillboardIntensity = static_cast<float>(D);
                            else if (PK == "BillboardSize") R.ReadVec2(N->BillboardSize);
                            else if (PK == "BillboardStyle" && R.ReadDouble(D)) N->BillboardStyle = static_cast<EBillboardStyle>(static_cast<uint32>(D));
                            else if (PK == "BillboardSoftFadeCm" && R.ReadDouble(D)) N->BillboardSoftFadeCm = static_cast<float>(D);
                            else if (PK == "DecalHalfExtents") R.ReadVec3(N->DecalHalfExtents);
                            else if (PK == "DecalColor") R.ReadVec3(N->DecalColor);
                            else if (PK == "DecalOpacity" && R.ReadDouble(D)) N->DecalOpacity = static_cast<float>(D);
                            else if (PK == "DecalRoughness" && R.ReadDouble(D)) N->DecalRoughness = static_cast<float>(D);
                            else if (PK == "DecalMetallic" && R.ReadDouble(D)) N->DecalMetallic = static_cast<float>(D);
                            else if (PK == "DecalStyle" && R.ReadDouble(D)) N->DecalStyle = static_cast<EDecalStyle>(static_cast<uint32>(D));
                            else if (PK == "DecalBlendMode" && R.ReadDouble(D)) N->DecalBlendMode = static_cast<EDecalBlendMode>(static_cast<uint32>(D));
                            else if (PK == "DecalSortOrder" && R.ReadDouble(D)) N->DecalSortOrder = static_cast<int32>(D);
                            else if (PK == "DecalAlbedoTexturePath") R.ReadString(N->DecalAlbedoTexturePath);
                            else if (PK == "TranslucentColor") R.ReadVec3(N->TranslucentColor);
                            else if (PK == "TranslucentOpacity" && R.ReadDouble(D)) N->TranslucentOpacity = static_cast<float>(D);
                            else if (PK == "TranslucentRoughness" && R.ReadDouble(D)) N->TranslucentRoughness = static_cast<float>(D);
                            else if (PK == "TranslucentIOR" && R.ReadDouble(D)) N->TranslucentIOR = static_cast<float>(D);
                            else if (PK == "TranslucentEmissive" && R.ReadDouble(D)) N->TranslucentEmissive = static_cast<float>(D);
                            else if (PK == "TranslucentShape" && R.ReadDouble(D)) N->TranslucentShape = static_cast<ETranslucentShape>(static_cast<uint32>(D));
                            else if (PK == "SkelColor") R.ReadVec3(N->SkelColor);
                            else if (PK == "SkelMetallic" && R.ReadDouble(D)) N->SkelMetallic = static_cast<float>(D);
                            else if (PK == "SkelRoughness" && R.ReadDouble(D)) N->SkelRoughness = static_cast<float>(D);
                            else if (PK == "SkelAnimSpeed" && R.ReadDouble(D)) N->SkelAnimSpeed = static_cast<float>(D);
                            else if (PK == "SkelAnimClip" && R.ReadDouble(D)) N->SkelAnimClip = static_cast<ESkeletalAnimClip>(static_cast<uint32>(D));
                            else if (PK == "SkelModelRelativePath") R.ReadString(N->SkelModelRelativePath);
                            else if (PK == "SkelClipIndex" && R.ReadDouble(D)) N->SkelClipIndex = static_cast<uint32>(D);
                            else if (PK == "SkelAnimMode") { FString MS; if (R.ReadString(MS)) N->SkelAnimMode = SkelAnimModeFromString(MS); }
                            else if (PK == "SkelStateMachine" && R.Match('{'))
                            {
                                FAnimStateMachine SM;
                                while (R.Peek() != '}' && R.Peek() != '\0')
                                {
                                    FString SMK;
                                    if (!R.ReadString(SMK) || !R.Match(':')) break;
                                    if (SMK == "EntryState" && R.ReadDouble(D)) SM.EntryState = static_cast<int32>(D);
                                    else if (SMK == "FloatParams" && R.Match('['))
                                    {
                                        while (R.Peek() != ']' && R.Peek() != '\0')
                                        {
                                            if (!R.Match('{')) break;
                                            FAnimFloatParam P;
                                            while (R.Peek() != '}' && R.Peek() != '\0')
                                            {
                                                FString FPK;
                                                if (!R.ReadString(FPK) || !R.Match(':')) break;
                                                if (FPK == "Name") R.ReadString(P.Name);
                                                else if (FPK == "Value" && R.ReadDouble(D)) P.Value = static_cast<float>(D);
                                                else if (FPK == "MinValue" && R.ReadDouble(D)) P.MinValue = static_cast<float>(D);
                                                else if (FPK == "MaxValue" && R.ReadDouble(D)) P.MaxValue = static_cast<float>(D);
                                                else R.SkipValue();
                                                R.Match(',');
                                            }
                                            R.Match('}');
                                            SM.FloatParams.push_back(std::move(P));
                                            R.Match(',');
                                        }
                                        R.Match(']');
                                    }
                                    else if (SMK == "States" && R.Match('['))
                                    {
                                        while (R.Peek() != ']' && R.Peek() != '\0')
                                        {
                                            if (!R.Match('{')) break;
                                            FAnimStateNode S;
                                            while (R.Peek() != '}' && R.Peek() != '\0')
                                            {
                                                FString STK;
                                                if (!R.ReadString(STK) || !R.Match(':')) break;
                                                if (STK == "Name") R.ReadString(S.Name);
                                                else if (STK == "ClipIndex" && R.ReadDouble(D)) S.ClipIndex = static_cast<uint32>(std::max(0.0, D));
                                                else if (STK == "PlayRate" && R.ReadDouble(D)) S.PlayRate = static_cast<float>(D);
                                                else if (STK == "bLoop") R.ReadBool(S.bLoop);
                                                else if (STK == "EditorPos") R.ReadVec2(S.EditorPos);
                                                else R.SkipValue();
                                                R.Match(',');
                                            }
                                            R.Match('}');
                                            SM.States.push_back(std::move(S));
                                            R.Match(',');
                                        }
                                        R.Match(']');
                                    }
                                    else if (SMK == "Transitions" && R.Match('['))
                                    {
                                        while (R.Peek() != ']' && R.Peek() != '\0')
                                        {
                                            if (!R.Match('{')) break;
                                            FAnimStateTransition T;
                                            while (R.Peek() != '}' && R.Peek() != '\0')
                                            {
                                                FString TRK;
                                                if (!R.ReadString(TRK) || !R.Match(':')) break;
                                                if (TRK == "FromState" && R.ReadDouble(D)) T.FromState = static_cast<int32>(D);
                                                else if (TRK == "ToState" && R.ReadDouble(D)) T.ToState = static_cast<int32>(D);
                                                else if (TRK == "ParamName") R.ReadString(T.ParamName);
                                                else if (TRK == "Op") { FString OS; if (R.ReadString(OS)) T.Op = AnimCompareOpFromString(OS); }
                                                else if (TRK == "Threshold" && R.ReadDouble(D)) T.Threshold = static_cast<float>(D);
                                                else if (TRK == "BlendDuration" && R.ReadDouble(D)) T.BlendDuration = static_cast<float>(std::max(0.0, D));
                                                else R.SkipValue();
                                                R.Match(',');
                                            }
                                            R.Match('}');
                                            SM.Transitions.push_back(std::move(T));
                                            R.Match(',');
                                        }
                                        R.Match(']');
                                    }
                                    else R.SkipValue();
                                    R.Match(',');
                                }
                                R.Match('}');
                                SM.ResetRuntime();
                                N->SkelStateMachine = std::move(SM);
                            }
                            else if (PK == "bIsFoliage") R.ReadBool(N->bIsFoliage);
                            else if (PK == "VegBaseColor") R.ReadVec3(N->VegBaseColor);
                            else if (PK == "VegTipColor") R.ReadVec3(N->VegTipColor);
                            else if (PK == "VegWindStrength" && R.ReadDouble(D)) N->VegWindStrength = static_cast<float>(D);
                            else if (PK == "VegWindSpeed" && R.ReadDouble(D)) N->VegWindSpeed = static_cast<float>(D);
                            else if (PK == "VegRoughness" && R.ReadDouble(D)) N->VegRoughness = static_cast<float>(D);
                            else R.SkipValue();
                            R.Match(',');
                        }
                        R.Match('}');
                    }
                    else
                    {
                        R.SkipValue();
                    }
                    R.Match(',');
                }
                R.Match('}');
                LoadedNodes.push_back(std::move(N));
                R.Match(',');
            }
            R.Match(']');
        }
        else if (Key == "ActiveSequenceIndex" && R.ReadDouble(D))
        {
            LoadedActiveSeqIdx = static_cast<int32>(std::max(0.0, D));
        }
        else if (Key == "AnimationSequence" && R.Match('{'))
        {
            bHasSeq = true;
            ReadSequenceJson(LoadedSeq);
        }
        else if (Key == "AnimationSequences" && R.Match('['))
        {
            while (R.Peek() != ']' && R.Peek() != '\0')
            {
                if (!R.Match('{')) break;
                FAnimationSequence SeqItem;
                ReadSequenceJson(SeqItem);
                LoadedSeqs.push_back(std::move(SeqItem));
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

    const std::filesystem::path ScenePathObj(FilePath);
    const std::filesystem::path SceneDirObj = ScenePathObj.has_parent_path()
        ? ScenePathObj.parent_path()
        : std::filesystem::current_path();
    const std::filesystem::path ResolvedModelPath = std::filesystem::path(ModelRelPath).is_absolute()
        ? std::filesystem::path(ModelRelPath)
        : (SceneDirObj / ModelRelPath);

    SceneFilePath = ScenePathObj.generic_string();
    SceneDirectory = SceneDirObj.generic_string();
    const FString SceneCacheDir = !ExplicitCacheDir.empty()
        ? ExplicitCacheDir
        : FPaths::SceneAssetCacheDir(SceneDirectory);

    if (Progress)
    {
        Progress->CompleteStage(
            ESceneImportStage::ParsingScene,
            std::to_string(LoadedNodes.size()) + " 节点 · " + std::filesystem::path(ModelRelPath).filename().string());
        if (Progress->IsCancelled())
        {
            return false;
        }
    }

    if (!PrepareStaticMeshSceneCPU(ResolvedModelPath.generic_string(), ReqInst, ReqLights, SceneCacheDir, Progress))
    {
        return false;
    }

    PointLightIntensityScale = LightScale;
    bEnablePointLights = bEnLights;
    DefaultBgmRelativePath = LoadedBgmRelPath;
    BgmRelativePath = LoadedBgmRelPath;
    if (bHasDefCam) DefaultCamera = LoadedDefCam;
    if (bHasCam) Camera = LoadedCam;
    bHasPrevViewProj = false;

    if (!LoadedNodes.empty())
    {
        AuxiliaryMeshes.clear();
        TMap<FString, TSharedPtr<UStaticMesh>> LoadedAuxCache;
        Nodes = std::move(LoadedNodes);
        NextNodeId = 1;
        RootLightsFolderId = 0;
        RootMeshesFolderId = 0;
        RootEffectsFolderId = 0;
        CameraNodeId = 0;
        EnvironmentNodeId = 0;
        SkyAtmosphereNodeId = 0;
        PrimarySunNodeId = 0;

        for (const auto& N : Nodes)
        {
            if (!N) continue;
            N->ChildIds.clear();
            NextNodeId = std::max(NextNodeId, N->Id + 1);
            if (N->Type == ESceneNodeType::Camera && CameraNodeId == 0) CameraNodeId = N->Id;
            if (N->Type == ESceneNodeType::PostProcessAndGI && EnvironmentNodeId == 0) EnvironmentNodeId = N->Id;
            if (N->Type == ESceneNodeType::SkyAtmosphere && SkyAtmosphereNodeId == 0) SkyAtmosphereNodeId = N->Id;
            if (N->Type == ESceneNodeType::DirectionalLight && PrimarySunNodeId == 0) PrimarySunNodeId = N->Id;
            if (N->Type == ESceneNodeType::SkeletalMesh && !N->SkelModelRelativePath.empty())
            {
                const std::filesystem::path ResolvedSkelPath = std::filesystem::path(N->SkelModelRelativePath).is_absolute()
                    ? std::filesystem::path(N->SkelModelRelativePath)
                    : (SceneDirObj / N->SkelModelRelativePath);
                const FString Key = ResolvedSkelPath.generic_string();
                auto CIt = LoadedAuxCache.find(Key);
                if (CIt != LoadedAuxCache.end())
                {
                    N->SkelMesh = CIt->second;
                }
                else
                {
                    FAssetImportOptions SkelOpts;
                    SkelOpts.bConvertToUECoords = true;
                    SkelOpts.UniformScale = 100.0f;
                    SkelOpts.bGenerateLODs = false;
                    SkelOpts.bBuildMeshlets = false;
                    SkelOpts.Progress = Progress;
                    TSharedPtr<UStaticMesh> SkelMesh = FAssetArchive::LoadOrCookStaticMesh(Key, SkelOpts, SceneCacheDir);
                    if (SkelMesh && SkelMesh->IsValid())
                    {
                        SkelMesh->DecodeTexturesCPU(Progress);
                        AuxiliaryMeshes.push_back(SkelMesh);
                        LoadedAuxCache.emplace(Key, SkelMesh);
                        N->SkelMesh = SkelMesh;
                    }
                    else
                    {
                        UNICORN_LOG(LogTemp, Warning, "加载分节点骨骼资产失败: %s", Key.c_str());
                    }
                }
            }
            else if (N->Type == ESceneNodeType::SkeletalMesh && PrimaryMesh && PrimaryMesh->HasSkeleton() && !N->SkelMesh)
            {
                N->SkelMesh = PrimaryMesh;
            }
            if (N->Type == ESceneNodeType::SkeletalMesh && N->SkelMesh && N->SkelMesh->HasSkeleton() &&
                N->SkelStateMachine.States.empty())
            {
                N->SkelStateMachine = FAnimStateMachine::CreateDefaultForSkeleton(N->SkelMesh->RenderData.Skeleton);
            }
            if (N->Type == ESceneNodeType::Folder && N->ParentId == 0)
            {
                if (N->Name == "光照") RootLightsFolderId = N->Id;
                else if (N->Name == "场景几何体") RootMeshesFolderId = N->Id;
                else if (N->Name == "特效与公告牌") RootEffectsFolderId = N->Id;
            }
        }
        for (const auto& N : Nodes)
        {
            if (!N || N->ParentId == 0) continue;
            if (FSceneNode* Parent = FindNode(N->ParentId))
            {
                Parent->ChildIds.push_back(N->Id);
            }
        }
    }

    if (!LoadedSeqs.empty())
    {
        AnimationSequences = std::move(LoadedSeqs);
        ActiveSequenceIndex = std::clamp(LoadedActiveSeqIdx, 0, static_cast<int32>(AnimationSequences.size()) - 1);
        AnimationSequence = AnimationSequences[static_cast<size_t>(ActiveSequenceIndex)];
        AnimationSequence.CurrentTime = 0.0f;
        BgmRelativePath = !AnimationSequence.BgmRelativePath.empty()
            ? AnimationSequence.BgmRelativePath
            : DefaultBgmRelativePath;
        AnimationSequence.EvaluateAndApply(*this, 0.0f);
    }
    else if (bHasSeq)
    {
        AnimationSequence = std::move(LoadedSeq);
        AnimationSequence.CurrentTime = 0.0f;
        AnimationSequences = { AnimationSequence };
        ActiveSequenceIndex = 0;
        BgmRelativePath = !AnimationSequence.BgmRelativePath.empty()
            ? AnimationSequence.BgmRelativePath
            : DefaultBgmRelativePath;
        AnimationSequence.EvaluateAndApply(*this, 0.0f);
    }
    else
    {
        EnsureAnimationSequenceList();
    }

    UpdateSceneGraphAndSyncScene(0.0f);
    UNICORN_LOG(LogTemp, Display, "已加载场景 [.uscene]: %s (节点=%zu, 序列=%zu [当前=%d], 轨道=%zu, 骨骼轨道=%zu, 缓存目录=%s)",
        SceneFilePath.c_str(), Nodes.size(), AnimationSequences.size(), ActiveSequenceIndex,
        AnimationSequence.Tracks.size(), AnimationSequence.SkeletalTracks.size(), SceneCacheDir.c_str());
    return true;
}

bool UWorld::LoadSceneFromFile(const FString& FilePath, FDynamicRHI& RHI)
{
    if (!PrepareSceneFromFileCPU(FilePath, nullptr))
    {
        return false;
    }
    CommitToGPU(RHI, nullptr);
    return true;
}
