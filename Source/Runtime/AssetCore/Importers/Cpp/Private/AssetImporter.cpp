#include "AssetImporter.h"
#include "MeshProcessor.h"

#include <assimp/Importer.hpp>
#include <assimp/scene.h>
#include <assimp/postprocess.h>
#include <assimp/GltfMaterial.h>
#include <assimp/ProgressHandler.hpp>

#define STB_IMAGE_IMPLEMENTATION
#include <stb_image.h>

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
                Progress->UpdateProgress(0.10f + 0.30f * Clamped, static_cast<uint32>(Clamped * 100.0f), 100u, Detail);
            }
            return true;
        }

    private:
        FSceneImportProgress* Progress = nullptr;
        FString Detail;
    };

    FString ToLowerExt(FStringView Path)
    {
        FString Ext = std::filesystem::path(Path).extension().string();
        std::transform(Ext.begin(), Ext.end(), Ext.begin(), [](unsigned char C) {
            return static_cast<char>(std::tolower(C));
        });
        return Ext;
    }

    void AppendNodeRecursive(
        const aiScene* Scene,
        const aiNode* Node,
        const aiMatrix4x4& ParentTransform,
        const FAssetImportOptions& Options,
        FStaticMeshLOD& OutLOD)
    {
        const aiMatrix4x4 Global = ParentTransform * Node->mTransformation;
        aiMatrix3x3 NormalMat(Global);
        NormalMat.Inverse().Transpose();

        for (unsigned int m = 0; m < Node->mNumMeshes; ++m)
        {
            const aiMesh* Mesh = Scene->mMeshes[Node->mMeshes[m]];
            if (!Mesh || Mesh->mNumVertices == 0) continue;

            const uint32 BaseVertex = static_cast<uint32>(OutLOD.Vertices.size());
            const uint32 FirstIndex = static_cast<uint32>(OutLOD.Indices.size());

            OutLOD.Vertices.reserve(OutLOD.Vertices.size() + Mesh->mNumVertices);
            for (unsigned int v = 0; v < Mesh->mNumVertices; ++v)
            {
                aiVector3D Pos = Global * Mesh->mVertices[v];
                const FVector UEPos = ConvertPositionToUE(Pos, Options.UniformScale, Options.bConvertToUECoords);

                FVector UENorm = FVector::UpVector();
                if (Mesh->HasNormals())
                {
                    aiVector3D N = NormalMat * Mesh->mNormals[v];
                    UENorm = ConvertDirToUE(N, Options.bConvertToUECoords);
                }

                FVector UETan = FVector::ForwardVector();
                if (Mesh->HasTangentsAndBitangents())
                {
                    aiVector3D T = NormalMat * Mesh->mTangents[v];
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
                OutLOD.Vertices.push_back(Vert);
            }

            for (unsigned int f = 0; f < Mesh->mNumFaces; ++f)
            {
                const aiFace& Face = Mesh->mFaces[f];
                if (Face.mNumIndices == 3)
                {
                    OutLOD.Indices.push_back(BaseVertex + Face.mIndices[0]);
                    OutLOD.Indices.push_back(BaseVertex + Face.mIndices[1]);
                    OutLOD.Indices.push_back(BaseVertex + Face.mIndices[2]);
                }
            }

            const uint32 IndexCount = static_cast<uint32>(OutLOD.Indices.size()) - FirstIndex;
            if (IndexCount > 0)
            {
                OutLOD.Sections.push_back({ Mesh->mMaterialIndex, FirstIndex, IndexCount });
            }
        }

        for (unsigned int c = 0; c < Node->mNumChildren; ++c)
        {
            AppendNodeRecursive(Scene, Node->mChildren[c], Global, Options, OutLOD);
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
    Assimp::Importer Importer;
    const FString FileName = std::filesystem::path(FilePath).filename().string();
    if (Options.Progress)
    {
        Options.Progress->SetStage(ESceneImportStage::ImportingGeometry, 0.10f, FileName, 0, 100);
        Importer.SetProgressHandler(new FAssimpImportProgressHandler(Options.Progress, FileName));
    }

    const FString Ext = ToLowerExt(FilePath);
    unsigned int Flags =
        aiProcess_Triangulate |
        aiProcess_GenSmoothNormals |
        aiProcess_CalcTangentSpace |
        aiProcess_JoinIdenticalVertices |
        aiProcess_FlipUVs;

    const aiScene* Scene = Importer.ReadFile(FilePath.c_str(), Flags);
    if (Options.Progress && Options.Progress->IsCancelled())
    {
        UNICORN_LOG(LogAssetCore, Display, "用户取消了模型导入: %s", FilePath.c_str());
        return nullptr;
    }
    if (!Scene || !Scene->mRootNode || (Scene->mFlags & AI_SCENE_FLAGS_INCOMPLETE))
    {
        UNICORN_LOG(LogAssetCore, Error, "Assimp 导入失败 [%s]: %s", FilePath.c_str(), Importer.GetErrorString());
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
            MatData.AlbedoTexturePath = (BaseDir / TexPath.C_Str()).generic_string();
        }

        aiString MRTexPath;
        if ((Mat->GetTexture(AI_MATKEY_GLTF_PBRMETALLICROUGHNESS_METALLICROUGHNESS_TEXTURE, &MRTexPath) == AI_SUCCESS ||
             Mat->GetTexture(aiTextureType_METALNESS, 0, &MRTexPath) == AI_SUCCESS ||
             Mat->GetTexture(aiTextureType_DIFFUSE_ROUGHNESS, 0, &MRTexPath) == AI_SUCCESS) &&
            MRTexPath.length > 0)
        {
            MatData.MetallicRoughnessTexturePath = (BaseDir / MRTexPath.C_Str()).generic_string();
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
            // glTF defaults metallicFactor to 1.0 when MR texture exists, 0.0 otherwise (avoid black non-metals)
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
            MatData.EmissiveTexturePath = (BaseDir / EmissiveTexPath.C_Str()).generic_string();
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
        Mesh->RenderData.Materials.push_back(std::move(MatData));
    }

    FStaticMeshLOD LOD0;
    AppendNodeRecursive(Scene, Scene->mRootNode, aiMatrix4x4(), Options, LOD0);
    if (LOD0.Vertices.empty() || LOD0.Indices.empty())
    {
        UNICORN_LOG(LogAssetCore, Error, "Assimp 导入场景不含有效三角网格: %s", FilePath.c_str());
        return nullptr;
    }

    FMeshProcessor::OptimizeLOD(LOD0, Options.Progress);
    if (Options.Progress && Options.Progress->IsCancelled())
    {
        return nullptr;
    }
    if (Options.bBuildMeshlets)
    {
        FMeshProcessor::BuildMeshlets(LOD0, Options.Progress);
        if (Options.Progress && Options.Progress->IsCancelled())
        {
            return nullptr;
        }
    }

    Mesh->RenderData.LocalBounds = FMeshProcessor::ComputeBounds(LOD0);
    Mesh->RenderData.LODs.push_back(std::move(LOD0));

    if (Options.bGenerateLODs && Mesh->RenderData.LODs[0].Indices.size() >= 180)
    {
        if (Options.Progress)
        {
            Options.Progress->UpdateProgress(0.62f, 1, 1, Mesh->Name + " (LOD1)");
        }
        FStaticMeshLOD LOD1 = FMeshProcessor::GenerateSimplifiedLOD(Mesh->RenderData.LODs[0], 0.5f);
        if (!LOD1.Indices.empty())
        {
            if (Options.bBuildMeshlets)
            {
                FMeshProcessor::BuildMeshlets(LOD1);
            }
            Mesh->RenderData.LODs.push_back(std::move(LOD1));
        }
    }

    const auto& FinalLOD0 = Mesh->RenderData.LODs[0];
    UNICORN_LOG(LogAssetCore, Display,
        "Assimp 导入成功 [%s]: LOD=%zu, 顶点=%zu, 三角形=%zu, 材质=%zu, Meshlets=%zu",
        Mesh->Name.c_str(),
        Mesh->RenderData.LODs.size(),
        FinalLOD0.Vertices.size(),
        FinalLOD0.Indices.size() / 3,
        Mesh->RenderData.Materials.size(),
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
