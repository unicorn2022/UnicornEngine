#include "GPUScene.h"
#include "DynamicRHI.h"

static_assert(sizeof(FStaticMeshVertex) == 48, "FStaticMeshVertex must be 48 bytes for VisibilityResolve");

namespace
{
    float ComputeMaxScale(const FMatrix& M)
    {
        const float Sx = std::sqrt(M.M[0][0] * M.M[0][0] + M.M[0][1] * M.M[0][1] + M.M[0][2] * M.M[0][2]);
        const float Sy = std::sqrt(M.M[1][0] * M.M[1][0] + M.M[1][1] * M.M[1][1] + M.M[1][2] * M.M[1][2]);
        const float Sz = std::sqrt(M.M[2][0] * M.M[2][0] + M.M[2][1] * M.M[2][1] + M.M[2][2] * M.M[2][2]);
        return std::max({ Sx, Sy, Sz, 1e-4f });
    }
}

void FGPUScene::UploadFromScene(FDynamicRHI& RHI, const FScene& Scene)
{
    Shutdown();

    TArray<FStaticMeshVertex> Vertices;
    TArray<uint32> Indices;
    TArray<FGPUMaterialData> Materials;
    TArray<FGPUSceneInstance> Instances;

    // Deduplicate mesh geometry uploads inside the unified pools
    TMap<const UStaticMesh*, std::pair<uint32, uint32>> MeshOffsets; // (BaseVertex, FirstIndex)
    TMap<const UStaticMesh*, uint32> MeshMaterialBase;

    for (const auto& Proxy : Scene.Primitives)
    {
        if (!Proxy || !Proxy->bVisible || !Proxy->Mesh || !Proxy->Mesh->IsValid())
        {
            continue;
        }

        const UStaticMesh* Mesh = Proxy->Mesh.get();
        const auto& LOD0 = Mesh->RenderData.LODs[0];

        uint32 BaseVertex = 0;
        uint32 BaseIndex = 0;
        auto GeomIt = MeshOffsets.find(Mesh);
        if (GeomIt == MeshOffsets.end())
        {
            BaseVertex = static_cast<uint32>(Vertices.size());
            BaseIndex = static_cast<uint32>(Indices.size());
            Vertices.insert(Vertices.end(), LOD0.Vertices.begin(), LOD0.Vertices.end());
            Indices.insert(Indices.end(), LOD0.Indices.begin(), LOD0.Indices.end());
            MeshOffsets.emplace(Mesh, std::make_pair(BaseVertex, BaseIndex));
        }
        else
        {
            BaseVertex = GeomIt->second.first;
            BaseIndex = GeomIt->second.second;
        }

        uint32 MatBase = 0;
        auto MatIt = MeshMaterialBase.find(Mesh);
        if (MatIt == MeshMaterialBase.end())
        {
            MatBase = static_cast<uint32>(Materials.size());
            const auto& SrcMats = Mesh->RenderData.Materials;
            if (SrcMats.empty())
            {
                FGPUMaterialData DefaultMat;
                Materials.push_back(DefaultMat);
            }
            else
            {
                for (size_t i = 0; i < SrcMats.size(); ++i)
                {
                    FGPUMaterialData GM;
                    std::memcpy(GM.BaseColor, SrcMats[i].BaseColor, sizeof(GM.BaseColor));
                    GM.Metallic = SrcMats[i].Metallic;
                    GM.Roughness = SrcMats[i].Roughness;
                    GM.ShadingModelId = 1.0f / 255.0f;
                    if (i < Mesh->MaterialAlbedoTextures.size() && Mesh->MaterialAlbedoTextures[i])
                    {
                        GM.AlbedoTexIdx = Mesh->MaterialAlbedoTextures[i]->GetBindlessIndex();
                    }
                    Materials.push_back(GM);
                }
            }
            MeshMaterialBase.emplace(Mesh, MatBase);
        }
        else
        {
            MatBase = MatIt->second;
        }

        // Compute world bounding sphere from LocalBounds
        const FBox& B = Mesh->RenderData.LocalBounds;
        const FVector LocalCenter = B.bIsValid ? (B.Min + B.Max) * 0.5f : FVector::ZeroVector();
        const float LocalRadius = B.bIsValid ? (B.Max - B.Min).Size() * 0.5f : 100.0f;
        const FVector WorldCenter = Proxy->LocalToWorld.TransformPosition(LocalCenter);
        const float WorldRadius = LocalRadius * ComputeMaxScale(Proxy->LocalToWorld) * 1.05f;

        for (const auto& Sec : LOD0.Sections)
        {
            FGPUSceneInstance Inst;
            std::memcpy(Inst.WorldMatrix, Proxy->LocalToWorld.Data(), sizeof(Inst.WorldMatrix));
            std::memcpy(Inst.PrevWorldMatrix, Proxy->PrevLocalToWorld.Data(), sizeof(Inst.PrevWorldMatrix));
            Inst.WorldBoundsSphere[0] = WorldCenter.X;
            Inst.WorldBoundsSphere[1] = WorldCenter.Y;
            Inst.WorldBoundsSphere[2] = WorldCenter.Z;
            Inst.WorldBoundsSphere[3] = WorldRadius;
            Inst.BaseVertex = BaseVertex;
            Inst.FirstIndex = BaseIndex + Sec.FirstIndex;
            Inst.IndexCount = Sec.IndexCount;
            const uint32 MatCount = static_cast<uint32>(std::max<size_t>(1, Mesh->RenderData.Materials.size()));
            Inst.MaterialIndex = MatBase + (Sec.MaterialIndex < MatCount ? Sec.MaterialIndex : 0);
            Instances.push_back(Inst);
        }
    }

    if (Instances.empty() || Vertices.empty() || Indices.empty())
    {
        return;
    }

    const uint64 VBBytes = Vertices.size() * sizeof(FStaticMeshVertex);
    const uint64 IBBytes = Indices.size() * sizeof(uint32);
    const uint64 InstBytes = Instances.size() * sizeof(FGPUSceneInstance);
    const uint64 MatBytes = Materials.size() * sizeof(FGPUMaterialData);

    VertexPoolBuffer = RHI.CreateBuffer(
        { VBBytes, sizeof(FStaticMeshVertex),
          EBufferUsageFlags::VertexBuffer | EBufferUsageFlags::StorageBuffer | EBufferUsageFlags::ShaderDeviceAddress,
          "GPUScene_VertexPool" },
        Vertices.data());

    IndexPoolBuffer = RHI.CreateBuffer(
        { IBBytes, sizeof(uint32),
          EBufferUsageFlags::IndexBuffer | EBufferUsageFlags::StorageBuffer | EBufferUsageFlags::ShaderDeviceAddress,
          "GPUScene_IndexPool" },
        Indices.data());

    InstanceBuffer = RHI.CreateBuffer(
        { InstBytes, sizeof(FGPUSceneInstance),
          EBufferUsageFlags::StorageBuffer | EBufferUsageFlags::ShaderDeviceAddress,
          "GPUScene_Instances" },
        Instances.data());

    MaterialBuffer = RHI.CreateBuffer(
        { MatBytes, sizeof(FGPUMaterialData),
          EBufferUsageFlags::StorageBuffer | EBufferUsageFlags::ShaderDeviceAddress,
          "GPUScene_Materials" },
        Materials.data());

    InstanceCount = static_cast<uint32>(Instances.size());
    GpuPersistentBytes = VBBytes + IBBytes + InstBytes + MatBytes;

    UNICORN_LOG(LogRDG, Display,
        "FGPUScene 上传完成 | 实例=%u | 顶点=%zu | 索引=%zu | 材质=%zu | 持久显存=%.2f KB",
        InstanceCount, Vertices.size(), Indices.size(), Materials.size(),
        static_cast<double>(GpuPersistentBytes) / 1024.0);
}

void FGPUScene::Shutdown()
{
    InstanceBuffer.reset();
    MaterialBuffer.reset();
    VertexPoolBuffer.reset();
    IndexPoolBuffer.reset();
    InstanceCount = 0;
    GpuPersistentBytes = 0;
}
