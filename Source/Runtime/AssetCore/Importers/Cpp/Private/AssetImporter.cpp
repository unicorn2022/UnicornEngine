#include "AssetImporter.h"
#include "ParallelObjImporter.h"
#include "MeshProcessor.h"
#include "HAL/TaskGraph.h"

#include <assimp/Importer.hpp>
#include <assimp/scene.h>
#include <assimp/postprocess.h>
#include <assimp/GltfMaterial.h>
#include <assimp/ProgressHandler.hpp>
#include <meshoptimizer.h>

#define STB_IMAGE_IMPLEMENTATION
#include <stb_image.h>
#define STB_IMAGE_WRITE_IMPLEMENTATION
#include <stb_image_write.h>

DEFINE_LOG_CATEGORY(LogAssetCore);

namespace
{
    // Convert standard RH Y-Up (+X Right, +Y Up, -Z Forward) -> UE LH Z-Up (+X Forward, +Y Right, +Z Up)
    inline FVector ConvertPositionToUE(const aiVector3D& P, float Scale, bool bConvert)
    {
        if (!bConvert)
        {
            return FVector(P.x * Scale, P.y * Scale, P.z * Scale);
        }
        return FVector(-P.z * Scale, P.x * Scale, P.y * Scale);
    }

    inline FVector ConvertDirToUE(const aiVector3D& D, bool bConvert)
    {
        if (!bConvert)
        {
            return FVector(D.x, D.y, D.z).GetSafeNormal();
        }
        return FVector(-D.z, D.x, D.y).GetSafeNormal();
    }

    FString FormatCountWAssimp(uint64 Count)
    {
        char Buf[32]{};
        if (Count >= 10000)
        {
            std::snprintf(Buf, sizeof(Buf), "%.1f万", static_cast<double>(Count) / 10000.0);
        }
        else
        {
            std::snprintf(Buf, sizeof(Buf), "%llu", static_cast<unsigned long long>(Count));
        }
        return FString(Buf);
    }

    class FAssimpImportProgressHandler final : public Assimp::ProgressHandler
    {
    public:
        FAssimpImportProgressHandler(FSceneImportProgress* InProgress, FString InDetail)
            : Progress(InProgress), Detail(std::move(InDetail))
        {
        }

        bool Update(float Percentage) override
        {
            if (!Progress)
            {
                return true;
            }
            if (Progress->IsCancelled())
            {
                return false;
            }
            if (Percentage >= 0.0f)
            {
                const float Clamped = std::clamp(Percentage, 0.0f, 1.0f);
                Progress->UpdateStageFraction(
                    ESceneImportStage::ParsingGeometry,
                    Clamped,
                    static_cast<uint64>(Clamped * 100.0f),
                    100u,
                    Detail);
            }
            return true;
        }

    private:
        FSceneImportProgress* Progress = nullptr;
        FString Detail;
    };

    FString ResolveAssimpTexturePath(
        const aiScene* Scene,
        const aiString& TexPath,
        const std::filesystem::path& BaseDir,
        const FString& ModelName)
    {
        const FString Raw = TexPath.C_Str();
        if (Raw.empty()) return {};

        const aiTexture* Embedded = Scene ? Scene->GetEmbeddedTexture(Raw.c_str()) : nullptr;
        if (Embedded || (!Raw.empty() && Raw[0] == '*'))
        {
            if (Embedded)
            {
                std::error_code Ec;
                const std::filesystem::path OutDir = BaseDir / "ExtractedTextures";
                std::filesystem::create_directories(OutDir, Ec);
                const FString SafeIdx = (!Raw.empty() && Raw[0] == '*') ? Raw.substr(1) : "0";
                FString Ext = (Embedded->mHeight == 0 && Embedded->achFormatHint[0] != '\0')
                    ? FString(Embedded->achFormatHint) : FString("png");
                const std::filesystem::path OutPath = OutDir / (ModelName + "_tex_" + SafeIdx + "." + Ext);
                if (!std::filesystem::exists(OutPath, Ec))
                {
                    if (Embedded->mHeight == 0)
                    {
                        std::ofstream Out(OutPath, std::ios::binary | std::ios::trunc);
                        if (Out.is_open())
                        {
                            Out.write(reinterpret_cast<const char*>(Embedded->pcData), static_cast<std::streamsize>(Embedded->mWidth));
                        }
                    }
                    else
                    {
                        const size_t Count = static_cast<size_t>(Embedded->mWidth) * static_cast<size_t>(Embedded->mHeight);
                        TArray<uint8> RGBA(Count * 4u);
                        for (size_t i = 0; i < Count; ++i)
                        {
                            RGBA[i * 4 + 0] = Embedded->pcData[i].r;
                            RGBA[i * 4 + 1] = Embedded->pcData[i].g;
                            RGBA[i * 4 + 2] = Embedded->pcData[i].b;
                            RGBA[i * 4 + 3] = Embedded->pcData[i].a;
                        }
                        FTextureImporter::SavePNG(OutPath.generic_string(), Embedded->mWidth, Embedded->mHeight, RGBA.data());
                    }
                }
                return OutPath.generic_string();
            }
        }

        return (BaseDir / Raw).generic_string();
    }

    FString ToLowerExt(FStringView Path)
    {
        FString Ext = std::filesystem::path(Path).extension().string();
        std::transform(Ext.begin(), Ext.end(), Ext.begin(), [](unsigned char C) {
            return static_cast<char>(std::tolower(C));
        });
        return Ext;
    }

    struct FRawMaterialBucket
    {
        uint32 MaterialIndex = 0;
        TArray<FStaticMeshVertex> Vertices;
        TArray<FBoneInfluence> Influences;
        TArray<uint32> Indices;
        bool bNeedNormals = false;
        bool bNeedTangents = false;
    };

    inline FMatrix AiMatToFMatrix(const aiMatrix4x4& M)
    {
        glm::mat4 Out(1.0f);
        // Assimp aiMatrix4x4 is row-major; GLM mat4 is column-major
        Out[0][0] = M.a1; Out[1][0] = M.a2; Out[2][0] = M.a3; Out[3][0] = M.a4;
        Out[0][1] = M.b1; Out[1][1] = M.b2; Out[2][1] = M.b3; Out[3][1] = M.b4;
        Out[0][2] = M.c1; Out[1][2] = M.c2; Out[2][2] = M.c3; Out[3][2] = M.c4;
        Out[0][3] = M.d1; Out[1][3] = M.d2; Out[2][3] = M.d3; Out[3][3] = M.d4;
        return FMatrix(Out);
    }

    inline void AddBoneWeight(FBoneInfluence& Inf, uint32 BoneIdx, float Weight)
    {
        if (Weight <= 1e-6f) return;
        // Find empty slot or smallest existing weight
        int32 MinSlot = 0;
        float MinW = Inf.BoneWeights[0];
        for (int32 i = 0; i < 4; ++i)
        {
            if (Inf.BoneWeights[i] <= 0.0f)
            {
                Inf.BoneIndices[i] = BoneIdx;
                Inf.BoneWeights[i] = Weight;
                return;
            }
            if (Inf.BoneWeights[i] < MinW)
            {
                MinW = Inf.BoneWeights[i];
                MinSlot = i;
            }
        }
        if (Weight > MinW)
        {
            Inf.BoneIndices[MinSlot] = BoneIdx;
            Inf.BoneWeights[MinSlot] = Weight;
        }
    }

    inline void NormalizeBoneInfluence(FBoneInfluence& Inf)
    {
        float Sum = Inf.BoneWeights[0] + Inf.BoneWeights[1] + Inf.BoneWeights[2] + Inf.BoneWeights[3];
        if (Sum > 1e-6f)
        {
            const float Inv = 1.0f / Sum;
            for (int i = 0; i < 4; ++i) Inf.BoneWeights[i] *= Inv;
        }
        else
        {
            Inf.BoneIndices[0] = 0;
            Inf.BoneWeights[0] = 1.0f;
            Inf.BoneWeights[1] = Inf.BoneWeights[2] = Inf.BoneWeights[3] = 0.0f;
        }
    }

    bool SceneHasBones(const aiScene* Scene)
    {
        if (!Scene) return false;
        for (unsigned int m = 0; m < Scene->mNumMeshes; ++m)
        {
            if (Scene->mMeshes[m] && Scene->mMeshes[m]->HasBones())
            {
                return true;
            }
        }
        return false;
    }

    int32 BuildSkeletonHierarchy(
        const aiNode* Node,
        int32 ParentIdx,
        FSkeletonData& OutSkel,
        TMap<FString, int32>& NodeNameToIdx)
    {
        if (!Node) return -1;
        const int32 ThisIdx = static_cast<int32>(OutSkel.Nodes.size());
        FSkeletonNode SN;
        SN.Name = Node->mName.C_Str();
        SN.ParentIndex = ParentIdx;
        SN.BoneIndex = -1;
        SN.LocalBindMatrix = AiMatToFMatrix(Node->mTransformation);
        OutSkel.Nodes.push_back(SN);
        if (!SN.Name.empty())
        {
            NodeNameToIdx[SN.Name] = ThisIdx;
        }
        for (unsigned int c = 0; c < Node->mNumChildren; ++c)
        {
            BuildSkeletonHierarchy(Node->mChildren[c], ThisIdx, OutSkel, NodeNameToIdx);
        }
        return ThisIdx;
    }

    void CollectNodeTrianglesByMaterial(
        const aiScene* Scene,
        const aiNode* Node,
        const aiMatrix4x4& ParentTransform,
        const FAssetImportOptions& Options,
        TArray<FRawMaterialBucket>& Buckets,
        bool bHasSkeleton,
        TMap<FString, uint32>* BoneNameToIdx,
        FSkeletonData* OutSkeleton,
        const TMap<FString, int32>* NodeNameToIdx)
    {
        const aiMatrix4x4 Global = ParentTransform * Node->mTransformation;
        aiMatrix3x3 NormalMat(Global);
        NormalMat.Inverse().Transpose();

        for (unsigned int m = 0; m < Node->mNumMeshes; ++m)
        {
            const aiMesh* Mesh = Scene->mMeshes[Node->mMeshes[m]];
            if (!Mesh || Mesh->mNumVertices == 0) continue;

            const uint32 MatIdx = std::min<uint32>(Mesh->mMaterialIndex, static_cast<uint32>(Buckets.size() - 1));
            auto& Bucket = Buckets[MatIdx];
            Bucket.MaterialIndex = MatIdx;
            if (!Mesh->HasNormals()) Bucket.bNeedNormals = true;
            if (!Mesh->HasTangentsAndBitangents()) Bucket.bNeedTangents = true;

            const uint32 BaseVertex = static_cast<uint32>(Bucket.Vertices.size());
            Bucket.Vertices.reserve(BaseVertex + Mesh->mNumVertices);
            if (bHasSkeleton)
            {
                Bucket.Influences.resize(BaseVertex + Mesh->mNumVertices);
                for (unsigned int v = 0; v < Mesh->mNumVertices; ++v)
                {
                    Bucket.Influences[BaseVertex + v].BoneWeights[0] = 0.0f;
                }
            }

            const bool bMeshSkinned = bHasSkeleton && Mesh->HasBones();
            for (unsigned int v = 0; v < Mesh->mNumVertices; ++v)
            {
                // Skinned meshes keep raw mesh-space vertices; skeleton hierarchy holds node transforms
                const aiVector3D Pos = bMeshSkinned ? Mesh->mVertices[v] : (Global * Mesh->mVertices[v]);
                const FVector UEPos = ConvertPositionToUE(Pos, Options.UniformScale, Options.bConvertToUECoords);

                FVector UENorm(0.0f, 0.0f, 1.0f);
                if (Mesh->HasNormals())
                {
                    const aiVector3D N = bMeshSkinned ? Mesh->mNormals[v] : (NormalMat * Mesh->mNormals[v]);
                    UENorm = ConvertDirToUE(N, Options.bConvertToUECoords);
                }

                FVector UETan(1.0f, 0.0f, 0.0f);
                if (Mesh->HasTangentsAndBitangents())
                {
                    const aiVector3D T = bMeshSkinned ? Mesh->mTangents[v] : (NormalMat * Mesh->mTangents[v]);
                    UETan = ConvertDirToUE(T, Options.bConvertToUECoords);
                }

                FStaticMeshVertex Vert;
                Vert.Position[0] = UEPos.X; Vert.Position[1] = UEPos.Y; Vert.Position[2] = UEPos.Z;
                Vert.Normal[0]   = UENorm.X; Vert.Normal[1]   = UENorm.Y; Vert.Normal[2]   = UENorm.Z;
                Vert.Tangent[0]  = UETan.X;  Vert.Tangent[1]  = UETan.Y;  Vert.Tangent[2]  = UETan.Z; Vert.Tangent[3] = 1.0f;
                if (Mesh->HasTextureCoords(0))
                {
                    Vert.UV[0] = Mesh->mTextureCoords[0][v].x;
                    Vert.UV[1] = Mesh->mTextureCoords[0][v].y;
                }
                Bucket.Vertices.push_back(Vert);
            }

            if (bMeshSkinned && BoneNameToIdx && OutSkeleton && NodeNameToIdx)
            {
                for (unsigned int b = 0; b < Mesh->mNumBones; ++b)
                {
                    const aiBone* Bone = Mesh->mBones[b];
                    if (!Bone) continue;
                    const FString BName = Bone->mName.C_Str();
                    uint32 GlobalBoneIdx = 0;
                    auto BIt = BoneNameToIdx->find(BName);
                    if (BIt == BoneNameToIdx->end())
                    {
                        if (OutSkeleton->Bones.size() >= FSkeletonData::MaxGpuBones) continue;
                        GlobalBoneIdx = static_cast<uint32>(OutSkeleton->Bones.size());
                        (*BoneNameToIdx)[BName] = GlobalBoneIdx;
                        FSkeletonBone SB;
                        SB.Name = BName;
                        auto NIt = NodeNameToIdx->find(BName);
                        if (NIt != NodeNameToIdx->end())
                        {
                            SB.NodeIndex = NIt->second;
                            OutSkeleton->Nodes[static_cast<size_t>(NIt->second)].BoneIndex = static_cast<int32>(GlobalBoneIdx);
                        }
                        SB.OffsetMatrix = AiMatToFMatrix(Bone->mOffsetMatrix);
                        OutSkeleton->Bones.push_back(std::move(SB));
                    }
                    else
                    {
                        GlobalBoneIdx = BIt->second;
                    }

                    for (unsigned int w = 0; w < Bone->mNumWeights; ++w)
                    {
                        const aiVertexWeight& VW = Bone->mWeights[w];
                        if (VW.mVertexId < Mesh->mNumVertices)
                        {
                            AddBoneWeight(Bucket.Influences[BaseVertex + VW.mVertexId], GlobalBoneIdx, VW.mWeight);
                        }
                    }
                }
                for (unsigned int v = 0; v < Mesh->mNumVertices; ++v)
                {
                    NormalizeBoneInfluence(Bucket.Influences[BaseVertex + v]);
                }
            }
            else if (bHasSkeleton)
            {
                for (unsigned int v = 0; v < Mesh->mNumVertices; ++v)
                {
                    NormalizeBoneInfluence(Bucket.Influences[BaseVertex + v]);
                }
            }

            Bucket.Indices.reserve(Bucket.Indices.size() + static_cast<size_t>(Mesh->mNumFaces) * 3u);
            for (unsigned int f = 0; f < Mesh->mNumFaces; ++f)
            {
                const aiFace& Face = Mesh->mFaces[f];
                if (Face.mNumIndices == 3)
                {
                    Bucket.Indices.push_back(BaseVertex + Face.mIndices[0]);
                    Bucket.Indices.push_back(BaseVertex + Face.mIndices[1]);
                    Bucket.Indices.push_back(BaseVertex + Face.mIndices[2]);
                }
            }
        }

        for (unsigned int c = 0; c < Node->mNumChildren; ++c)
        {
            CollectNodeTrianglesByMaterial(Scene, Node->mChildren[c], Global, Options, Buckets,
                bHasSkeleton, BoneNameToIdx, OutSkeleton, NodeNameToIdx);
        }
    }

    void ComputeNormalsAndTangentsParallel(FRawMaterialBucket& Bucket)
    {
        const size_t VertCount = Bucket.Vertices.size();
        const size_t TriCount = Bucket.Indices.size() / 3;
        if (VertCount == 0 || TriCount == 0) return;

        if (Bucket.bNeedNormals)
        {
            TArray<FVector> NormAccum(VertCount, FVector(0.0f, 0.0f, 0.0f));
            for (size_t t = 0; t < TriCount; ++t)
            {
                const uint32 I0 = Bucket.Indices[t * 3 + 0];
                const uint32 I1 = Bucket.Indices[t * 3 + 1];
                const uint32 I2 = Bucket.Indices[t * 3 + 2];
                const FVector P0(Bucket.Vertices[I0].Position[0], Bucket.Vertices[I0].Position[1], Bucket.Vertices[I0].Position[2]);
                const FVector P1(Bucket.Vertices[I1].Position[0], Bucket.Vertices[I1].Position[1], Bucket.Vertices[I1].Position[2]);
                const FVector P2(Bucket.Vertices[I2].Position[0], Bucket.Vertices[I2].Position[1], Bucket.Vertices[I2].Position[2]);
                const FVector FN = FVector::CrossProduct(P1 - P0, P2 - P0);
                NormAccum[I0] = NormAccum[I0] + FN;
                NormAccum[I1] = NormAccum[I1] + FN;
                NormAccum[I2] = NormAccum[I2] + FN;
            }
            for (size_t v = 0; v < VertCount; ++v)
            {
                const float LenSq = NormAccum[v].SizeSquared();
                if (LenSq > 1e-12f)
                {
                    const FVector N = NormAccum[v] * (1.0f / std::sqrt(LenSq));
                    Bucket.Vertices[v].Normal[0] = N.X;
                    Bucket.Vertices[v].Normal[1] = N.Y;
                    Bucket.Vertices[v].Normal[2] = N.Z;
                }
                else
                {
                    Bucket.Vertices[v].Normal[0] = 0.0f;
                    Bucket.Vertices[v].Normal[1] = 0.0f;
                    Bucket.Vertices[v].Normal[2] = 1.0f;
                }
            }
        }

        if (Bucket.bNeedTangents)
        {
            TArray<FVector> TanAccum(VertCount, FVector(0.0f, 0.0f, 0.0f));
            TArray<FVector> BitanAccum(VertCount, FVector(0.0f, 0.0f, 0.0f));
            for (size_t t = 0; t < TriCount; ++t)
            {
                const uint32 I0 = Bucket.Indices[t * 3 + 0];
                const uint32 I1 = Bucket.Indices[t * 3 + 1];
                const uint32 I2 = Bucket.Indices[t * 3 + 2];
                const auto& V0 = Bucket.Vertices[I0];
                const auto& V1 = Bucket.Vertices[I1];
                const auto& V2 = Bucket.Vertices[I2];

                const float E1x = V1.Position[0] - V0.Position[0];
                const float E1y = V1.Position[1] - V0.Position[1];
                const float E1z = V1.Position[2] - V0.Position[2];
                const float E2x = V2.Position[0] - V0.Position[0];
                const float E2y = V2.Position[1] - V0.Position[1];
                const float E2z = V2.Position[2] - V0.Position[2];

                const float DU1 = V1.UV[0] - V0.UV[0];
                const float DV1 = V1.UV[1] - V0.UV[1];
                const float DU2 = V2.UV[0] - V0.UV[0];
                const float DV2 = V2.UV[1] - V0.UV[1];

                const float Det = DU1 * DV2 - DU2 * DV1;
                if (std::abs(Det) < 1e-10f) continue;
                const float InvDet = 1.0f / Det;

                const FVector T((DV2 * E1x - DV1 * E2x) * InvDet, (DV2 * E1y - DV1 * E2y) * InvDet, (DV2 * E1z - DV1 * E2z) * InvDet);
                const FVector B((-DU2 * E1x + DU1 * E2x) * InvDet, (-DU2 * E1y + DU1 * E2y) * InvDet, (-DU2 * E1z + DU1 * E2z) * InvDet);

                TanAccum[I0] = TanAccum[I0] + T;
                TanAccum[I1] = TanAccum[I1] + T;
                TanAccum[I2] = TanAccum[I2] + T;
                BitanAccum[I0] = BitanAccum[I0] + B;
                BitanAccum[I1] = BitanAccum[I1] + B;
                BitanAccum[I2] = BitanAccum[I2] + B;
            }

            for (size_t v = 0; v < VertCount; ++v)
            {
                const FVector N(Bucket.Vertices[v].Normal[0], Bucket.Vertices[v].Normal[1], Bucket.Vertices[v].Normal[2]);
                FVector T = TanAccum[v] - N * FVector::DotProduct(N, TanAccum[v]);
                const float LenSq = T.SizeSquared();
                if (LenSq > 1e-10f)
                {
                    T = T * (1.0f / std::sqrt(LenSq));
                    const float W = (FVector::DotProduct(FVector::CrossProduct(N, T), BitanAccum[v]) < 0.0f) ? -1.0f : 1.0f;
                    Bucket.Vertices[v].Tangent[0] = T.X;
                    Bucket.Vertices[v].Tangent[1] = T.Y;
                    Bucket.Vertices[v].Tangent[2] = T.Z;
                    Bucket.Vertices[v].Tangent[3] = W;
                }
                else
                {
                    const FVector Up = (std::abs(N.Z) < 0.999f) ? FVector(0.0f, 0.0f, 1.0f) : FVector(1.0f, 0.0f, 0.0f);
                    const FVector FallbackT = FVector::CrossProduct(Up, N).GetSafeNormal();
                    Bucket.Vertices[v].Tangent[0] = FallbackT.X;
                    Bucket.Vertices[v].Tangent[1] = FallbackT.Y;
                    Bucket.Vertices[v].Tangent[2] = FallbackT.Z;
                    Bucket.Vertices[v].Tangent[3] = 1.0f;
                }
            }
        }
    }
}

bool FAssimpImporter::CanImport(FStringView FilePath) const
{
    const FString Ext = ToLowerExt(FilePath);
    return Ext == ".obj" || Ext == ".fbx" || Ext == ".gltf" || Ext == ".glb" || Ext == ".dae";
}

TSharedPtr<UStaticMesh> FAssimpImporter::ImportStaticMesh(const FString& FilePath, const FAssetImportOptions& Options)
{
    const FString Ext = ToLowerExt(FilePath);

    // Route single-file .obj through the multi-threaded chunked parser first; fall back to Assimp if unsupported
    if (Ext == ".obj")
    {
        FParallelObjImporter ParallelObj;
        if (TSharedPtr<UStaticMesh> ObjMesh = ParallelObj.ImportStaticMesh(FilePath, Options))
        {
            return ObjMesh;
        }
        if (Options.Progress && Options.Progress->IsCancelled())
        {
            return nullptr;
        }
    }

    Assimp::Importer Importer;
    const FString FileName = std::filesystem::path(FilePath).filename().string();
    std::error_code SizeEc;
    const uint64 FileSize = std::filesystem::file_size(FilePath, SizeEc);
    if (Options.Progress)
    {
        char InfoBuf[128]{};
        if (!SizeEc)
        {
            std::snprintf(InfoBuf, sizeof(InfoBuf), "%s · %.1f MB", FileName.c_str(), static_cast<double>(FileSize) / (1024.0 * 1024.0));
        }
        else
        {
            std::snprintf(InfoBuf, sizeof(InfoBuf), "%s", FileName.c_str());
        }
        Options.Progress->SetSourceInfo(InfoBuf);
        Options.Progress->BeginStage(ESceneImportStage::ParsingGeometry, 100, "%", FileName + " (Assimp)");
        Importer.SetProgressHandler(new FAssimpImportProgressHandler(Options.Progress, FileName));
    }

    // Keep only lightweight Assimp flags; vertex dedup, normals & tangents run in parallel on FTaskGraph
    unsigned int Flags = aiProcess_Triangulate | aiProcess_FlipUVs;

    const aiScene* Scene = Importer.ReadFile(FilePath.c_str(), Flags);
    if (Options.Progress && Options.Progress->IsCancelled())
    {
        UNICORN_LOG(LogAssetCore, Display, "用户取消了模型导入: %s", FilePath.c_str());
        return nullptr;
    }
    if (!Scene || !Scene->mRootNode || (Scene->mFlags & AI_SCENE_FLAGS_INCOMPLETE))
    {
        const FString Err = Importer.GetErrorString();
        UNICORN_LOG(LogAssetCore, Error, "Assimp 导入失败 [%s]: %s", FilePath.c_str(), Err.c_str());
        if (Options.Progress)
        {
            Options.Progress->FailStage(ESceneImportStage::ParsingGeometry, Err);
        }
        return nullptr;
    }

    auto Mesh = std::make_shared<UStaticMesh>();
    Mesh->SourcePath = FilePath;
    Mesh->Name = std::filesystem::path(FilePath).stem().string();

    // Import materials
    const std::filesystem::path BaseDir = std::filesystem::path(FilePath).parent_path();
    Mesh->RenderData.Materials.reserve(Scene->mNumMaterials);
    for (unsigned int i = 0; i < Scene->mNumMaterials; ++i)
    {
        const aiMaterial* Mat = Scene->mMaterials[i];
        FMaterialAssetData MatData;
        aiString MatName;
        if (Mat->Get(AI_MATKEY_NAME, MatName) == AI_SUCCESS)
        {
            MatData.Name = MatName.C_Str();
        }
        aiColor4D Diffuse(0.78f, 0.78f, 0.80f, 1.0f);
        if (aiGetMaterialColor(Mat, AI_MATKEY_BASE_COLOR, &Diffuse) == AI_SUCCESS ||
            aiGetMaterialColor(Mat, AI_MATKEY_COLOR_DIFFUSE, &Diffuse) == AI_SUCCESS)
        {
            MatData.BaseColor[0] = Diffuse.r;
            MatData.BaseColor[1] = Diffuse.g;
            MatData.BaseColor[2] = Diffuse.b;
            MatData.BaseColor[3] = Diffuse.a;
        }
        aiString TexPath;
        if ((Mat->GetTexture(aiTextureType_BASE_COLOR, 0, &TexPath) == AI_SUCCESS ||
             Mat->GetTexture(aiTextureType_DIFFUSE, 0, &TexPath) == AI_SUCCESS) &&
            TexPath.length > 0)
        {
            MatData.AlbedoTexturePath = ResolveAssimpTexturePath(Scene, TexPath, BaseDir, Mesh->Name);
        }

        aiString MRTexPath;
        if ((Mat->GetTexture(AI_MATKEY_GLTF_PBRMETALLICROUGHNESS_METALLICROUGHNESS_TEXTURE, &MRTexPath) == AI_SUCCESS ||
             Mat->GetTexture(aiTextureType_METALNESS, 0, &MRTexPath) == AI_SUCCESS ||
             Mat->GetTexture(aiTextureType_DIFFUSE_ROUGHNESS, 0, &MRTexPath) == AI_SUCCESS) &&
            MRTexPath.length > 0)
        {
            MatData.MetallicRoughnessTexturePath = ResolveAssimpTexturePath(Scene, MRTexPath, BaseDir, Mesh->Name);
        }

        const bool bIsGltf = (Ext == ".gltf" || Ext == ".glb");
        float Metallic = 0.0f;
        if (Mat->Get(AI_MATKEY_METALLIC_FACTOR, Metallic) == AI_SUCCESS)
        {
            MatData.Metallic = (bIsGltf && MatData.MetallicRoughnessTexturePath.empty() && Metallic > 0.99f)
                ? 0.0f : std::clamp(Metallic, 0.0f, 1.0f);
        }
        else
        {
            MatData.Metallic = (bIsGltf && !MatData.MetallicRoughnessTexturePath.empty()) ? 1.0f : 0.0f;
        }

        float Roughness = 0.55f;
        if (Mat->Get(AI_MATKEY_ROUGHNESS_FACTOR, Roughness) == AI_SUCCESS)
        {
            MatData.Roughness = std::clamp(Roughness, 0.05f, 1.0f);
        }
        else if (bIsGltf && !MatData.MetallicRoughnessTexturePath.empty())
        {
            MatData.Roughness = 1.0f;
        }

        aiColor4D Emissive(0.0f, 0.0f, 0.0f, 1.0f);
        if (aiGetMaterialColor(Mat, AI_MATKEY_COLOR_EMISSIVE, &Emissive) == AI_SUCCESS)
        {
            MatData.EmissiveColor[0] = std::max(0.0f, Emissive.r);
            MatData.EmissiveColor[1] = std::max(0.0f, Emissive.g);
            MatData.EmissiveColor[2] = std::max(0.0f, Emissive.b);
        }
        float EmissiveIntensity = 1.0f;
        if (Mat->Get(AI_MATKEY_EMISSIVE_INTENSITY, EmissiveIntensity) == AI_SUCCESS && EmissiveIntensity > 0.0f)
        {
            MatData.EmissiveColor[0] *= EmissiveIntensity;
            MatData.EmissiveColor[1] *= EmissiveIntensity;
            MatData.EmissiveColor[2] *= EmissiveIntensity;
        }
        aiString EmissiveTexPath;
        if (Mat->GetTexture(aiTextureType_EMISSIVE, 0, &EmissiveTexPath) == AI_SUCCESS &&
            EmissiveTexPath.length > 0)
        {
            MatData.EmissiveTexturePath = ResolveAssimpTexturePath(Scene, EmissiveTexPath, BaseDir, Mesh->Name);
            const float MaxEm = std::max({ MatData.EmissiveColor[0], MatData.EmissiveColor[1], MatData.EmissiveColor[2] });
            if (MaxEm <= 1e-5f)
            {
                MatData.EmissiveColor[0] = 1.0f;
                MatData.EmissiveColor[1] = 1.0f;
                MatData.EmissiveColor[2] = 1.0f;
            }
        }

        aiString AlphaMode;
        if (Mat->Get(AI_MATKEY_GLTF_ALPHAMODE, AlphaMode) == AI_SUCCESS &&
            std::strcmp(AlphaMode.C_Str(), "MASK") == 0)
        {
            MatData.bAlphaMasked = true;
            float Cutoff = 0.5f;
            if (Mat->Get(AI_MATKEY_GLTF_ALPHACUTOFF, Cutoff) == AI_SUCCESS)
            {
                MatData.AlphaCutoff = std::clamp(Cutoff, 0.01f, 0.99f);
            }
        }
        aiString OpacityTexPath;
        if (Mat->GetTexture(aiTextureType_OPACITY, 0, &OpacityTexPath) == AI_SUCCESS &&
            OpacityTexPath.length > 0)
        {
            MatData.OpacityTexturePath = ResolveAssimpTexturePath(Scene, OpacityTexPath, BaseDir, Mesh->Name);
            MatData.bAlphaMasked = true;
            if (MatData.AlphaCutoff <= 0.0f) MatData.AlphaCutoff = 0.5f;
        }

        // Extended glTF 2.0 / PBR materials (KHR_materials_transmission, volume, ior, clearcoat, unlit)
        float TransFactor = 0.0f;
        if (Mat->Get(AI_MATKEY_TRANSMISSION_FACTOR, TransFactor) == AI_SUCCESS)
        {
            MatData.TransmissionFactor = std::clamp(TransFactor, 0.0f, 1.0f);
        }
        aiString TransTexPath;
        if (Mat->GetTexture(AI_MATKEY_TRANSMISSION_TEXTURE, &TransTexPath) == AI_SUCCESS &&
            TransTexPath.length > 0)
        {
            MatData.TransmissionTexturePath = ResolveAssimpTexturePath(Scene, TransTexPath, BaseDir, Mesh->Name);
        }
        float IorVal = 1.5f;
        if (Mat->Get(AI_MATKEY_REFRACTI, IorVal) == AI_SUCCESS && IorVal >= 1.0f)
        {
            MatData.IOR = std::clamp(IorVal, 1.0f, 3.0f);
        }
        float ThickVal = 0.0f;
        if (Mat->Get(AI_MATKEY_VOLUME_THICKNESS_FACTOR, ThickVal) == AI_SUCCESS)
        {
            MatData.ThicknessFactor = std::max(0.0f, ThickVal);
        }
        aiString ThickTexPath;
        if (Mat->GetTexture(AI_MATKEY_VOLUME_THICKNESS_TEXTURE, &ThickTexPath) == AI_SUCCESS &&
            ThickTexPath.length > 0)
        {
            MatData.ThicknessTexturePath = ResolveAssimpTexturePath(Scene, ThickTexPath, BaseDir, Mesh->Name);
        }
        float AttenDist = 1.0f;
        if (Mat->Get(AI_MATKEY_VOLUME_ATTENUATION_DISTANCE, AttenDist) == AI_SUCCESS && AttenDist > 0.0f)
        {
            MatData.AttenuationDistance = std::max(0.001f, AttenDist);
        }
        aiColor4D AttenCol(1.0f, 1.0f, 1.0f, 1.0f);
        if (aiGetMaterialColor(Mat, AI_MATKEY_VOLUME_ATTENUATION_COLOR, &AttenCol) == AI_SUCCESS)
        {
            MatData.AttenuationColor[0] = std::clamp(AttenCol.r, 0.001f, 1.0f);
            MatData.AttenuationColor[1] = std::clamp(AttenCol.g, 0.001f, 1.0f);
            MatData.AttenuationColor[2] = std::clamp(AttenCol.b, 0.001f, 1.0f);
        }
        float CoatFactor = 0.0f;
        if (Mat->Get(AI_MATKEY_CLEARCOAT_FACTOR, CoatFactor) == AI_SUCCESS)
        {
            MatData.ClearCoatFactor = std::clamp(CoatFactor, 0.0f, 1.0f);
        }
        float CoatRough = 0.1f;
        if (Mat->Get(AI_MATKEY_CLEARCOAT_ROUGHNESS_FACTOR, CoatRough) == AI_SUCCESS)
        {
            MatData.ClearCoatRoughness = std::clamp(CoatRough, 0.04f, 1.0f);
        }

        // BlendMode classification
        if (MatData.TransmissionFactor > 0.01f ||
            (Mat->Get(AI_MATKEY_GLTF_ALPHAMODE, AlphaMode) == AI_SUCCESS && std::strcmp(AlphaMode.C_Str(), "BLEND") == 0))
        {
            MatData.BlendMode = EMaterialBlendMode::Translucent;
        }
        else if (MatData.bAlphaMasked)
        {
            MatData.BlendMode = EMaterialBlendMode::Masked;
        }

        // ShadingModel classification
        int ShadingModeInt = 0;
        if (Mat->Get(AI_MATKEY_SHADING_MODEL, ShadingModeInt) == AI_SUCCESS &&
            (ShadingModeInt == aiShadingMode_NoShading || ShadingModeInt == aiShadingMode_Unlit))
        {
            MatData.ShadingModel = EShadingModelID::Unlit;
        }
        else if (MatData.ClearCoatFactor > 0.01f)
        {
            MatData.ShadingModel = EShadingModelID::ClearCoat;
        }
        else if (MatData.ThicknessFactor > 0.01f && MatData.TransmissionFactor <= 0.01f)
        {
            MatData.ShadingModel = EShadingModelID::Subsurface;
        }
        else
        {
            MatData.ShadingModel = EShadingModelID::DefaultLit;
        }
        Mesh->RenderData.Materials.push_back(std::move(MatData));
    }

    if (Mesh->RenderData.Materials.empty())
    {
        Mesh->RenderData.Materials.push_back({});
    }

    const bool bHasSkeleton = SceneHasBones(Scene);
    TMap<FString, int32> NodeNameToIdx;
    TMap<FString, uint32> BoneNameToIdx;
    if (bHasSkeleton)
    {
        auto& Skel = Mesh->RenderData.Skeleton;
        const float S = Options.UniformScale;
        glm::mat4 Conv(0.0f);
        if (Options.bConvertToUECoords)
        {
            // (x, y, z) -> (-z * S, x * S, y * S)
            Conv[2][0] = -S;
            Conv[0][1] =  S;
            Conv[1][2] =  S;
            Conv[3][3] =  1.0f;
        }
        else
        {
            Conv[0][0] = S;
            Conv[1][1] = S;
            Conv[2][2] = S;
            Conv[3][3] = 1.0f;
        }
        Skel.CoordConvertMatrix = FMatrix(Conv);
        Skel.InvCoordConvertMatrix = Skel.CoordConvertMatrix.Inverted();
        BuildSkeletonHierarchy(Scene->mRootNode, -1, Skel, NodeNameToIdx);
    }

    const uint32 MatCount = static_cast<uint32>(Mesh->RenderData.Materials.size());
    TArray<FRawMaterialBucket> AllBuckets(MatCount);
    CollectNodeTrianglesByMaterial(Scene, Scene->mRootNode, aiMatrix4x4(), Options, AllBuckets,
        bHasSkeleton, &BoneNameToIdx, &Mesh->RenderData.Skeleton, &NodeNameToIdx);

    // Import Assimp keyframe animations into FSkeletonData
    if (bHasSkeleton && Scene->mNumAnimations > 0)
    {
        auto& Skel = Mesh->RenderData.Skeleton;
        Skel.Clips.reserve(Scene->mNumAnimations);
        for (unsigned int a = 0; a < Scene->mNumAnimations; ++a)
        {
            const aiAnimation* Anim = Scene->mAnimations[a];
            if (!Anim) continue;
            FSkeletalAnimationClip Clip;
            Clip.Name = (Anim->mName.length > 0) ? Anim->mName.C_Str() : (FString("Clip_") + std::to_string(a));
            Clip.TicksPerSecond = (Anim->mTicksPerSecond > 1e-4) ? static_cast<float>(Anim->mTicksPerSecond) : 25.0f;
            Clip.DurationSeconds = std::max(1e-3f, static_cast<float>(Anim->mDuration) / Clip.TicksPerSecond);

            for (unsigned int c = 0; c < Anim->mNumChannels; ++c)
            {
                const aiNodeAnim* NA = Anim->mChannels[c];
                if (!NA) continue;
                auto NIt = NodeNameToIdx.find(NA->mNodeName.C_Str());
                if (NIt == NodeNameToIdx.end()) continue;

                FSkeletalAnimChannel Ch;
                Ch.NodeIndex = NIt->second;
                Ch.PositionKeys.reserve(NA->mNumPositionKeys);
                for (unsigned int k = 0; k < NA->mNumPositionKeys; ++k)
                {
                    const auto& Key = NA->mPositionKeys[k];
                    Ch.PositionKeys.push_back({ static_cast<float>(Key.mTime) / Clip.TicksPerSecond,
                        FVector(Key.mValue.x, Key.mValue.y, Key.mValue.z) });
                }
                Ch.RotationKeys.reserve(NA->mNumRotationKeys);
                for (unsigned int k = 0; k < NA->mNumRotationKeys; ++k)
                {
                    const auto& Key = NA->mRotationKeys[k];
                    Ch.RotationKeys.push_back({ static_cast<float>(Key.mTime) / Clip.TicksPerSecond,
                        FQuat(Key.mValue.x, Key.mValue.y, Key.mValue.z, Key.mValue.w) });
                }
                Ch.ScaleKeys.reserve(NA->mNumScalingKeys);
                for (unsigned int k = 0; k < NA->mNumScalingKeys; ++k)
                {
                    const auto& Key = NA->mScalingKeys[k];
                    Ch.ScaleKeys.push_back({ static_cast<float>(Key.mTime) / Clip.TicksPerSecond,
                        FVector(Key.mValue.x, Key.mValue.y, Key.mValue.z) });
                }
                Clip.Channels.push_back(std::move(Ch));
            }
            Skel.Clips.push_back(std::move(Clip));
        }
    }

    TArray<uint32> ActiveIndices;
    uint64 RawTriCount = 0;
    for (uint32 m = 0; m < MatCount; ++m)
    {
        if (!AllBuckets[m].Indices.empty())
        {
            ActiveIndices.push_back(m);
            RawTriCount += AllBuckets[m].Indices.size() / 3;
        }
    }

    if (Options.Progress)
    {
        Options.Progress->CompleteStage(
            ESceneImportStage::ParsingGeometry,
            FormatCountWAssimp(RawTriCount) + "面 · " + std::to_string(MatCount) + "材质 (Assimp)");
        Options.Progress->BeginStage(
            ESceneImportStage::BuildingGeometry,
            static_cast<uint64>(ActiveIndices.size()),
            "材质段",
            "并行去重与切线计算...");
    }

    // Parallel vertex deduplication, normal generation, and tangent calculation per material bucket
    std::atomic<uint32> CompletedBuckets{ 0 };
    FTaskGraph::Get().ParallelFor(static_cast<uint32>(ActiveIndices.size()), [&](uint32 Idx)
    {
        if (Options.Progress && Options.Progress->IsCancelled()) return;
        auto& B = AllBuckets[ActiveIndices[Idx]];
        ComputeNormalsAndTangentsParallel(B);

        const size_t OrigVerts = B.Vertices.size();
        TArray<uint32> Remap(OrigVerts);
        const size_t UniqueVerts = meshopt_generateVertexRemap(
            Remap.data(),
            B.Indices.data(),
            B.Indices.size(),
            B.Vertices.data(),
            OrigVerts,
            sizeof(FStaticMeshVertex));

        TArray<FStaticMeshVertex> CompactVerts(UniqueVerts);
        TArray<uint32> CompactIndices(B.Indices.size());
        meshopt_remapVertexBuffer(CompactVerts.data(), B.Vertices.data(), OrigVerts, sizeof(FStaticMeshVertex), Remap.data());
        meshopt_remapIndexBuffer(CompactIndices.data(), B.Indices.data(), B.Indices.size(), Remap.data());
        if (bHasSkeleton && B.Influences.size() == OrigVerts)
        {
            TArray<FBoneInfluence> CompactInf(UniqueVerts);
            meshopt_remapVertexBuffer(CompactInf.data(), B.Influences.data(), OrigVerts, sizeof(FBoneInfluence), Remap.data());
            B.Influences = std::move(CompactInf);
        }
        B.Vertices = std::move(CompactVerts);
        B.Indices = std::move(CompactIndices);

        const uint32 Done = CompletedBuckets.fetch_add(1, std::memory_order_relaxed) + 1;
        if (Options.Progress)
        {
            Options.Progress->UpdateStage(
                ESceneImportStage::BuildingGeometry,
                Done,
                static_cast<uint64>(ActiveIndices.size()),
                Mesh->RenderData.Materials[B.MaterialIndex].Name);
        }
    });

    if (Options.Progress && Options.Progress->IsCancelled()) return nullptr;

    FStaticMeshLOD LOD0;
    for (uint32 MatIdx : ActiveIndices)
    {
        auto& B = AllBuckets[MatIdx];
        if (B.Vertices.empty() || B.Indices.empty()) continue;
        const uint32 BaseVert = static_cast<uint32>(LOD0.Vertices.size());
        const uint32 FirstIdx = static_cast<uint32>(LOD0.Indices.size());
        LOD0.Vertices.insert(LOD0.Vertices.end(), B.Vertices.begin(), B.Vertices.end());
        if (bHasSkeleton && B.Influences.size() == B.Vertices.size())
        {
            Mesh->RenderData.Skeleton.VertexInfluences.insert(
                Mesh->RenderData.Skeleton.VertexInfluences.end(), B.Influences.begin(), B.Influences.end());
        }
        LOD0.Indices.reserve(FirstIdx + B.Indices.size());
        for (uint32 I : B.Indices) LOD0.Indices.push_back(BaseVert + I);
        LOD0.Sections.push_back({ B.MaterialIndex, FirstIdx, static_cast<uint32>(B.Indices.size()) });
    }

    if (LOD0.Vertices.empty() || LOD0.Indices.empty())
    {
        UNICORN_LOG(LogAssetCore, Error, "Assimp 导入场景不含有效三角网格: %s", FilePath.c_str());
        return nullptr;
    }

    if (Options.Progress)
    {
        Options.Progress->CompleteStage(
            ESceneImportStage::BuildingGeometry,
            FormatCountWAssimp(LOD0.Vertices.size()) + "顶点 · " + std::to_string(LOD0.Sections.size()) + "材质段");
        Options.Progress->BeginStage(
            ESceneImportStage::OptimizingMeshlets,
            static_cast<uint64>(LOD0.Sections.size()) * 2u,
            "段",
            "LOD0 优化与 Meshlet 聚类...");
    }

    // Avoid vertex-cache reordering on skinned meshes so VertexInfluences stay 1:1 with LOD0.Vertices
    if (!bHasSkeleton)
    {
        FMeshProcessor::OptimizeLOD(LOD0, Options.Progress);
        if (Options.Progress && Options.Progress->IsCancelled()) return nullptr;
    }

    if (Options.bBuildMeshlets)
    {
        FMeshProcessor::BuildMeshlets(LOD0, Options.Progress, ESceneImportStage::OptimizingMeshlets, 0.5f, 0.5f);
        if (Options.Progress && Options.Progress->IsCancelled()) return nullptr;
    }

    if (Options.Progress)
    {
        Options.Progress->CompleteStage(
            ESceneImportStage::OptimizingMeshlets,
            FormatCountWAssimp(LOD0.Meshlets.size()) + " Meshlets");
    }

    Mesh->RenderData.LocalBounds = FMeshProcessor::ComputeBounds(LOD0);
    if (bHasSkeleton && Mesh->RenderData.Skeleton.IsValid())
    {
        TArray<FMatrix> BindMats;
        Mesh->RenderData.Skeleton.EvaluateBindPose(BindMats);
        if (!BindMats.empty() && Mesh->RenderData.Skeleton.VertexInfluences.size() == LOD0.Vertices.size())
        {
            FBox SkinnedBox;
            SkinnedBox.Min = FVector(1e30f);
            SkinnedBox.Max = FVector(-1e30f);
            for (size_t v = 0; v < LOD0.Vertices.size(); ++v)
            {
                const auto& V = LOD0.Vertices[v];
                const auto& Inf = Mesh->RenderData.Skeleton.VertexInfluences[v];
                const FVector P(V.Position[0], V.Position[1], V.Position[2]);
                FVector OutP(0.0f);
                for (int k = 0; k < 4; ++k)
                {
                    if (Inf.BoneWeights[k] > 1e-4f && Inf.BoneIndices[k] < BindMats.size())
                    {
                        OutP = OutP + BindMats[Inf.BoneIndices[k]].TransformPosition(P) * Inf.BoneWeights[k];
                    }
                }
                SkinnedBox.Min.X = std::min(SkinnedBox.Min.X, OutP.X);
                SkinnedBox.Min.Y = std::min(SkinnedBox.Min.Y, OutP.Y);
                SkinnedBox.Min.Z = std::min(SkinnedBox.Min.Z, OutP.Z);
                SkinnedBox.Max.X = std::max(SkinnedBox.Max.X, OutP.X);
                SkinnedBox.Max.Y = std::max(SkinnedBox.Max.Y, OutP.Y);
                SkinnedBox.Max.Z = std::max(SkinnedBox.Max.Z, OutP.Z);
                SkinnedBox.bIsValid = true;
            }
            if (SkinnedBox.bIsValid) Mesh->RenderData.LocalBounds = SkinnedBox;
        }
    }
    Mesh->RenderData.LODs.push_back(std::move(LOD0));

    if (Options.bGenerateLODs && Mesh->RenderData.LODs[0].Indices.size() >= 180)
    {
        if (Options.Progress)
        {
            Options.Progress->BeginStage(
                ESceneImportStage::GeneratingLODs,
                static_cast<uint64>(Mesh->RenderData.LODs[0].Sections.size()) * 2u,
                "段",
                "并行简化 LOD1...");
        }
        FStaticMeshLOD LOD1 = FMeshProcessor::GenerateSimplifiedLOD(Mesh->RenderData.LODs[0], 0.5f, Options.Progress);
        if (Options.Progress && Options.Progress->IsCancelled()) return nullptr;

        if (!LOD1.Indices.empty())
        {
            if (Options.bBuildMeshlets)
            {
                FMeshProcessor::BuildMeshlets(LOD1, Options.Progress, ESceneImportStage::GeneratingLODs, 0.5f, 0.5f);
            }
            const uint32 Lod1Tris = static_cast<uint32>(LOD1.Indices.size() / 3);
            Mesh->RenderData.LODs.push_back(std::move(LOD1));
            if (Options.Progress)
            {
                Options.Progress->CompleteStage(
                    ESceneImportStage::GeneratingLODs,
                    "LOD1 · " + FormatCountWAssimp(Lod1Tris) + "面");
            }
        }
        else if (Options.Progress)
        {
            Options.Progress->SkipStage(ESceneImportStage::GeneratingLODs, "简化后为空，跳过 LOD1");
        }
    }
    else if (Options.Progress)
    {
        Options.Progress->SkipStage(ESceneImportStage::GeneratingLODs, "网格较小，跳过 LOD1");
    }

    const auto& FinalLOD0 = Mesh->RenderData.LODs[0];
    UNICORN_LOG(LogAssetCore, Display,
        "Assimp 导入成功 [%s]: LOD=%zu, 顶点=%zu, 三角形=%zu, 材质=%zu, 合并段=%zu, Meshlets=%zu",
        Mesh->Name.c_str(),
        Mesh->RenderData.LODs.size(),
        FinalLOD0.Vertices.size(),
        FinalLOD0.Indices.size() / 3,
        Mesh->RenderData.Materials.size(),
        FinalLOD0.Sections.size(),
        FinalLOD0.Meshlets.size());

    return Mesh;
}

TSharedPtr<UTexture2D> FTextureImporter::LoadTextureRGBA8(const FString& FilePath, bool bSRGB)
{
    int W = 0, H = 0, Comp = 0;
    stbi_uc* Data = stbi_load(FilePath.c_str(), &W, &H, &Comp, STBI_rgb_alpha);
    if (!Data || W <= 0 || H <= 0)
    {
        UNICORN_LOG(LogAssetCore, Warning, "stb_image 加载纹理失败: %s", FilePath.c_str());
        return nullptr;
    }

    auto Tex = std::make_shared<UTexture2D>();
    Tex->Width = static_cast<uint32>(W);
    Tex->Height = static_cast<uint32>(H);
    Tex->bSRGB = bSRGB;
    const size_t Bytes = static_cast<size_t>(W) * static_cast<size_t>(H) * 4;
    Tex->PixelsRGBA8.assign(Data, Data + Bytes);
    stbi_image_free(Data);

    // Detect real cutout/transparency in the alpha channel (both low and high alpha present)
    bool bHasLowAlpha = false;
    bool bHasHighAlpha = false;
    const size_t PixelCount = static_cast<size_t>(W) * static_cast<size_t>(H);
    for (size_t i = 0; i < PixelCount; ++i)
    {
        const uint8 A = Tex->PixelsRGBA8[i * 4 + 3];
        if (A < 250) bHasLowAlpha = true;
        if (A > 5) bHasHighAlpha = true;
        if (bHasLowAlpha && bHasHighAlpha)
        {
            Tex->bHasAlphaTransparency = true;
            break;
        }
    }
    return Tex;
}

TSharedPtr<UTexture2D> FTextureImporter::CreateSolidColorTexture(uint8 R, uint8 G, uint8 B, uint8 A, bool bSRGB)
{
    auto Tex = std::make_shared<UTexture2D>();
    Tex->Width = 1;
    Tex->Height = 1;
    Tex->bSRGB = bSRGB;
    Tex->PixelsRGBA8 = { R, G, B, A };
    return Tex;
}

bool FTextureImporter::SavePNG(const FString& FilePath, uint32 Width, uint32 Height, const uint8* RGBA8Data)
{
    if (!RGBA8Data || Width == 0 || Height == 0 || FilePath.empty())
    {
        return false;
    }
    std::error_code Ec;
    const std::filesystem::path P(FilePath);
    if (P.has_parent_path())
    {
        std::filesystem::create_directories(P.parent_path(), Ec);
    }
    const int Ok = stbi_write_png(
        FilePath.c_str(),
        static_cast<int>(Width),
        static_cast<int>(Height),
        4,
        RGBA8Data,
        static_cast<int>(Width * 4u));
    return Ok != 0;
}
