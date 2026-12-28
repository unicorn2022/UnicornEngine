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

    struct FUploadedModelRange
    {
        uint32 BaseVertex = 0;
        uint32 MeshletOffset = 0;
        uint32 MeshletCount = 0;
        uint32 MaterialBase = 0;
    };
}

void FGPUScene::UploadFromScene(FDynamicRHI& RHI, const FScene& Scene)
{
    Shutdown();

    TArray<FStaticMeshVertex> Vertices;
    TArray<uint32> Indices;
    TArray<FGPUMeshlet> Meshlets;
    TArray<FGPUMaterialData> Materials;
    TArray<FGPUSceneInstance> Instances;
    TArray<FGPUMeshletInstance> MeshletInstances;
    CachedLocalCenters.clear();
    CachedLocalRadii.clear();
    InstanceProxies.clear();

    // Deduplicate vertices, meshlet draw indices, meshlet descriptors & materials per unique UStaticMesh
    TMap<const UStaticMesh*, FUploadedModelRange> ModelCache;

    for (const auto& Proxy : Scene.Primitives)
    {
        if (!Proxy || !Proxy->bVisible || !Proxy->Mesh || !Proxy->Mesh->IsValid())
        {
            continue;
        }

        const UStaticMesh* Mesh = Proxy->Mesh.get();
        const auto& LOD0 = Mesh->RenderData.LODs[0];
        if (LOD0.Meshlets.empty() || LOD0.MeshletDrawIndices.empty())
        {
            UNICORN_LOG(LogRDG, Warning, "模型 %s 缺少 Meshlet 展开数据，跳过加入 FGPUScene", Mesh->Name.c_str());
            continue;
        }

        FUploadedModelRange Range;
        auto CacheIt = ModelCache.find(Mesh);
        if (CacheIt == ModelCache.end())
        {
            Range.BaseVertex = static_cast<uint32>(Vertices.size());
            const uint32 BaseDrawIndex = static_cast<uint32>(Indices.size());
            Range.MeshletOffset = static_cast<uint32>(Meshlets.size());
            Range.MeshletCount = static_cast<uint32>(LOD0.Meshlets.size());
            Range.MaterialBase = static_cast<uint32>(Materials.size());

            // 1. Append model vertices and flattened meshlet draw indices
            Vertices.insert(Vertices.end(), LOD0.Vertices.begin(), LOD0.Vertices.end());
            Indices.insert(Indices.end(), LOD0.MeshletDrawIndices.begin(), LOD0.MeshletDrawIndices.end());

            // 2. Append model materials
            const auto& SrcMats = Mesh->RenderData.Materials;
            const uint32 MatCount = static_cast<uint32>(std::max<size_t>(1, SrcMats.size()));
            if (SrcMats.empty())
            {
                Materials.push_back(FGPUMaterialData{});
            }
            else
            {
                for (size_t i = 0; i < SrcMats.size(); ++i)
                {
                    FGPUMaterialData GM;
                    GM.BaseColor[0] = SrcMats[i].BaseColor[0];
                    GM.BaseColor[1] = SrcMats[i].BaseColor[1];
                    GM.BaseColor[2] = SrcMats[i].BaseColor[2];
                    const uint32 CutoffU16 = static_cast<uint32>(std::clamp(SrcMats[i].AlphaCutoff, 0.0f, 1.0f) * 65535.0f);
                    GM.Flags = (SrcMats[i].bAlphaMasked ? 1u : 0u) | (CutoffU16 << 16u);
                    GM.Metallic = SrcMats[i].Metallic;
                    GM.Roughness = SrcMats[i].Roughness;
                    GM.ShadingModelId = static_cast<float>(static_cast<uint32>(SrcMats[i].ShadingModel)) / 255.0f;
                    uint32 AlbedoIdx = 0xFFFFu;
                    uint32 MRIdx = 0xFFFFu;
                    if (i < Mesh->MaterialAlbedoTextures.size() && Mesh->MaterialAlbedoTextures[i])
                    {
                        AlbedoIdx = Mesh->MaterialAlbedoTextures[i]->GetBindlessIndex() & 0xFFFFu;
                    }
                    if (i < Mesh->MaterialMetallicRoughnessTextures.size() && Mesh->MaterialMetallicRoughnessTextures[i])
                    {
                        MRIdx = Mesh->MaterialMetallicRoughnessTextures[i]->GetBindlessIndex() & 0xFFFFu;
                    }
                    GM.PackTexIndices = AlbedoIdx | (MRIdx << 16u);
                    GM.EmissiveColor[0] = SrcMats[i].EmissiveColor[0];
                    GM.EmissiveColor[1] = SrcMats[i].EmissiveColor[1];
                    GM.EmissiveColor[2] = SrcMats[i].EmissiveColor[2];
                    uint32 EmIdx = 0xFFFFu;
                    if (i < Mesh->MaterialEmissiveTextures.size() && Mesh->MaterialEmissiveTextures[i])
                    {
                        EmIdx = Mesh->MaterialEmissiveTextures[i]->GetBindlessIndex() & 0xFFFFu;
                    }
                    GM.EmissiveTexIdx = EmIdx;
                    Materials.push_back(GM);
                }
            }

            // 3. Append opaque/masked model meshlet descriptors with global pool offsets
            // Translucent/transmissive materials are routed to FTranslucencyPass.
            Meshlets.reserve(Meshlets.size() + LOD0.Meshlets.size());
            for (const auto& ML : LOD0.Meshlets)
            {
                const uint32 LocalMatIdx = (ML.MaterialIndex < MatCount) ? ML.MaterialIndex : 0u;
                if (!SrcMats.empty() && LocalMatIdx < SrcMats.size() && SrcMats[LocalMatIdx].IsTranslucent())
                {
                    continue;
                }
                FGPUMeshlet GML;
                std::memcpy(GML.BoundsCenter, ML.BoundsCenter, sizeof(GML.BoundsCenter));
                GML.BoundsRadius = ML.BoundsRadius;
                std::memcpy(GML.ConeApex, ML.ConeApex, sizeof(GML.ConeApex));
                GML.ConeCutoff = ML.ConeCutoff;
                std::memcpy(GML.ConeAxis, ML.ConeAxis, sizeof(GML.ConeAxis));
                GML.FirstDrawIndex = BaseDrawIndex + ML.FirstDrawIndex;
                GML.VertexCount = ML.VertexCount;
                GML.TriangleCount = ML.TriangleCount;
                GML.MaterialIndex = Range.MaterialBase + LocalMatIdx;
                GML.Pad = 0;
                Meshlets.push_back(GML);
            }
            Range.MeshletCount = static_cast<uint32>(Meshlets.size()) - Range.MeshletOffset;

            ModelCache.emplace(Mesh, Range);
        }
        else
        {
            Range = CacheIt->second;
        }

        // Per-instance world bounding sphere
        const FBox& B = Mesh->RenderData.LocalBounds;
        const FVector LocalCenter = B.bIsValid ? (B.Min + B.Max) * 0.5f : FVector::ZeroVector();
        const float LocalRadius = B.bIsValid ? (B.Max - B.Min).Size() * 0.5f : 100.0f;
        const FVector WorldCenter = Proxy->LocalToWorld.TransformPosition(LocalCenter);
        const float WorldRadius = LocalRadius * ComputeMaxScale(Proxy->LocalToWorld) * 1.05f;

        const uint32 InstanceID = static_cast<uint32>(Instances.size());
        FGPUSceneInstance Inst;
        std::memcpy(Inst.WorldMatrix, Proxy->LocalToWorld.Data(), sizeof(Inst.WorldMatrix));
        std::memcpy(Inst.PrevWorldMatrix, Proxy->PrevLocalToWorld.Data(), sizeof(Inst.PrevWorldMatrix));
        Inst.WorldBoundsSphere[0] = WorldCenter.X;
        Inst.WorldBoundsSphere[1] = WorldCenter.Y;
        Inst.WorldBoundsSphere[2] = WorldCenter.Z;
        Inst.WorldBoundsSphere[3] = WorldRadius;
        Inst.BaseVertex = Range.BaseVertex;
        Inst.MeshletOffset = Range.MeshletOffset;
        Inst.MeshletCount = Range.MeshletCount;
        Inst.MaterialBase = Range.MaterialBase;
        Instances.push_back(Inst);
        InstanceProxies.push_back(Proxy.get());
        CachedLocalCenters.push_back(LocalCenter);
        CachedLocalRadii.push_back(LocalRadius);

        // Emit one culling work item per (Instance, Meshlet) pair
        MeshletInstances.reserve(MeshletInstances.size() + Range.MeshletCount);
        for (uint32 m = 0; m < Range.MeshletCount; ++m)
        {
            MeshletInstances.push_back({ InstanceID, Range.MeshletOffset + m });
        }
    }

    if (Instances.empty() || Meshlets.empty() || MeshletInstances.empty() || Vertices.empty() || Indices.empty())
    {
        return;
    }

    const uint64 VBBytes = Vertices.size() * sizeof(FStaticMeshVertex);
    const uint64 IBBytes = Indices.size() * sizeof(uint32);
    const uint64 MLBytes = Meshlets.size() * sizeof(FGPUMeshlet);
    const uint64 InstBytes = Instances.size() * sizeof(FGPUSceneInstance);
    const uint64 MLInstBytes = MeshletInstances.size() * sizeof(FGPUMeshletInstance);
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

    MeshletBuffer = RHI.CreateBuffer(
        { MLBytes, sizeof(FGPUMeshlet),
          EBufferUsageFlags::StorageBuffer | EBufferUsageFlags::ShaderDeviceAddress,
          "GPUScene_Meshlets" },
        Meshlets.data());

    InstanceBuffer = RHI.CreateBuffer(
        { InstBytes, sizeof(FGPUSceneInstance),
          EBufferUsageFlags::StorageBuffer | EBufferUsageFlags::ShaderDeviceAddress | EBufferUsageFlags::CpuVisible,
          "GPUScene_Instances" },
        Instances.data());
    CachedInstances = Instances;

    MeshletInstanceBuffer = RHI.CreateBuffer(
        { MLInstBytes, sizeof(FGPUMeshletInstance),
          EBufferUsageFlags::StorageBuffer | EBufferUsageFlags::ShaderDeviceAddress,
          "GPUScene_MeshletInstances" },
        MeshletInstances.data());

    MaterialBuffer = RHI.CreateBuffer(
        { MatBytes, sizeof(FGPUMaterialData),
          EBufferUsageFlags::StorageBuffer | EBufferUsageFlags::ShaderDeviceAddress,
          "GPUScene_Materials" },
        Materials.data());

    UniqueModelCount = static_cast<uint32>(ModelCache.size());
    UniqueMeshletCount = static_cast<uint32>(Meshlets.size());
    InstanceCount = static_cast<uint32>(Instances.size());
    MeshletInstanceCount = static_cast<uint32>(MeshletInstances.size());
    GpuPersistentBytes = VBBytes + IBBytes + MLBytes + InstBytes + MLInstBytes + MatBytes;

    UNICORN_LOG(LogRDG, Display,
        "FGPUScene 分模型去重上传完成 | 唯一模型=%u | 唯一Meshlet=%u | 场景实例=%u | 簇实例=%u | 顶点=%zu | 展开索引=%zu | 材质=%zu | 持久显存=%.2f KB",
        UniqueModelCount, UniqueMeshletCount, InstanceCount, MeshletInstanceCount,
        Vertices.size(), Indices.size(), Materials.size(),
        static_cast<double>(GpuPersistentBytes) / 1024.0);
}

void FGPUScene::SyncInstanceTransforms(FRHICommandList& Cmd, const FScene& Scene)
{
    if (!InstanceBuffer || CachedInstances.empty() || Scene.Primitives.size() < CachedInstances.size())
    {
        return;
    }

    bool bDirty = false;
    for (size_t i = 0; i < CachedInstances.size(); ++i)
    {
        const auto& Proxy = Scene.Primitives[i];
        if (!Proxy) continue;
        auto& Inst = CachedInstances[i];

        if (!Proxy->bVisible)
        {
            if (Inst.WorldBoundsSphere[3] >= 0.0f)
            {
                std::memset(Inst.WorldMatrix, 0, sizeof(Inst.WorldMatrix));
                Inst.WorldBoundsSphere[3] = -1.0f;
                bDirty = true;
            }
            continue;
        }

        const bool bMatChanged = std::memcmp(Inst.WorldMatrix, Proxy->LocalToWorld.Data(), sizeof(Inst.WorldMatrix)) != 0;
        const bool bWasHidden = (Inst.WorldBoundsSphere[3] < 0.0f);
        if (bMatChanged || bWasHidden)
        {
            std::memcpy(Inst.PrevWorldMatrix, bWasHidden ? Proxy->LocalToWorld.Data() : Inst.WorldMatrix, sizeof(Inst.PrevWorldMatrix));
            std::memcpy(Inst.WorldMatrix, Proxy->LocalToWorld.Data(), sizeof(Inst.WorldMatrix));
            const FVector WC = Proxy->LocalToWorld.TransformPosition(CachedLocalCenters[i]);
            const float WR = CachedLocalRadii[i] * ComputeMaxScale(Proxy->LocalToWorld) * 1.05f;
            Inst.WorldBoundsSphere[0] = WC.X;
            Inst.WorldBoundsSphere[1] = WC.Y;
            Inst.WorldBoundsSphere[2] = WC.Z;
            Inst.WorldBoundsSphere[3] = WR;
            bDirty = true;
        }
    }

    if (bDirty)
    {
        Cmd.UpdateBuffer(InstanceBuffer, CachedInstances.data(), CachedInstances.size() * sizeof(FGPUSceneInstance));
    }
}

void FGPUScene::Shutdown()
{
    CachedInstances.clear();
    InstanceProxies.clear();
    CachedLocalCenters.clear();
    CachedLocalRadii.clear();
    MeshletInstanceBuffer.reset();
    MeshletBuffer.reset();
    InstanceBuffer.reset();
    MaterialBuffer.reset();
    VertexPoolBuffer.reset();
    IndexPoolBuffer.reset();
    InstanceCount = 0;
    UniqueModelCount = 0;
    UniqueMeshletCount = 0;
    MeshletInstanceCount = 0;
    GpuPersistentBytes = 0;
}
