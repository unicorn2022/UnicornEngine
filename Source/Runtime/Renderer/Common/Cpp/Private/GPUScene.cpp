#include "GPUScene.h"
#include "DynamicRHI.h"
#include "AssetImporter.h"
#include "ShaderCompiler.h"
#include "SkeletalSkinningPass.h"
#include "MeshProcessor.h"
#include "UE59ExtendedGpuTypes.h"

static_assert(sizeof(FStaticMeshVertex) == 48, "FStaticMeshVertex must be 48 bytes for VisibilityResolve");

namespace
{
    struct FEmissiveUpdatePC
    {
        uint32 SourceBufIdx;
        uint32 EmissiveBufIdx;
        uint32 InstanceBufIdx;
        uint32 BlockSumsBufIdx;
        uint32 TriCount;
        uint32 NumBlocks;
        uint32 Pad0;
        uint32 Pad1;
    };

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
        uint32 VertexCount = 0;
        uint32 MeshletOffset = 0;
        uint32 MeshletCount = 0;
        uint32 TotalClusterCount = 0;
        uint32 MaterialBase = 0;
        uint32 RTOpaqueFirstTri = 0;
        uint32 RTOpaqueTriCount = 0;
        uint32 RTMaskedFirstTri = 0;
        uint32 RTMaskedTriCount = 0;
        uint32 ModelIndex = 0;
        uint32 RootBVHNodeIndex = 0;
        bool bHasAlphaMasked = false;
    };
}

void FGPUScene::UploadFromScene(FDynamicRHI& RHI, const FScene& Scene)
{
    Shutdown();

    TArray<FStaticMeshVertex> Vertices;
    TArray<uint32> Indices;
    TArray<uint32> MeshletUniqueVerts;
    TArray<uint32> MeshletLocalTris;
    TArray<FGPUMeshlet> Meshlets;
    TArray<FGPUClusterLODInfo> ClusterLODInfos;
    TArray<FGPUBVHNode> BVHNodes;
    TArray<uint32> InstanceBVHRoots;
    MaxBVHDepth = 0;
    TArray<FGPUMaterialData> Materials;
    TArray<FString> MaterialEmissiveTexPaths;
    TArray<FGPUSceneInstance> Instances;
    TArray<FGPUMeshletInstance> MeshletInstances;
    TArray<uint32> RTOpaqueIndices;
    TArray<uint32> RTTriangleMaterials;
    TArray<FRTInstanceInfo> RTInstanceInfos;
    TArray<FUploadedModelRange> UniqueModelRanges;
    TArray<uint32> InstanceModelIndices;
    TArray<FMatrix> InstanceWorldMatrices;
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
            Range.VertexCount = static_cast<uint32>(LOD0.Vertices.size());
            const uint32 BaseDrawIndex = static_cast<uint32>(Indices.size());
            Range.MeshletOffset = static_cast<uint32>(Meshlets.size());
            Range.MeshletCount = static_cast<uint32>(LOD0.Meshlets.size());
            Range.MaterialBase = static_cast<uint32>(Materials.size());
            Range.ModelIndex = static_cast<uint32>(UniqueModelRanges.size());
            TArray<uint32> ModelOpaqueIdx;
            TArray<uint32> ModelOpaqueMat;
            TArray<uint32> ModelMaskedIdx;
            TArray<uint32> ModelMaskedMat;

            // 1. Ensure ClusterDAG exists (auto-built for procedural meshes / cached assets)
            UStaticMesh* MutableMesh = const_cast<UStaticMesh*>(Mesh);
            if (!MutableMesh->RenderData.ClusterDAG.IsValid())
            {
                FMeshProcessor::BuildClusterDAG(MutableMesh->RenderData);
            }
            const FClusterDAGData& DAG = MutableMesh->RenderData.ClusterDAG;
            const bool bUseDAG = DAG.IsValid();

            // Append model vertices and flattened meshlet draw indices
            Vertices.insert(Vertices.end(), LOD0.Vertices.begin(), LOD0.Vertices.end());
            Indices.insert(Indices.end(),
                bUseDAG ? DAG.ClusterDrawIndices.begin() : LOD0.MeshletDrawIndices.begin(),
                bUseDAG ? DAG.ClusterDrawIndices.end()   : LOD0.MeshletDrawIndices.end());

            // 2. Append model materials
            const auto& SrcMats = Mesh->RenderData.Materials;
            const uint32 MatCount = static_cast<uint32>(std::max<size_t>(1, SrcMats.size()));
            if (SrcMats.empty())
            {
                Materials.push_back(FGPUMaterialData{});
                MaterialEmissiveTexPaths.emplace_back();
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
                    const uint32 Flags =
                        (SrcMats[i].bAlphaMasked ? 1u : 0u) |
                        ((SrcMats[i].bDoubleSided || SrcMats[i].bAlphaMasked) ? 2u : 0u);
                    GM.Flags = Flags | (CutoffU16 << 16u);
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
                    uint32 NormalIdx = 0xFFFFu;
                    if (i < Mesh->MaterialNormalTextures.size() && Mesh->MaterialNormalTextures[i])
                    {
                        NormalIdx = Mesh->MaterialNormalTextures[i]->GetBindlessIndex() & 0xFFFFu;
                    }
                    GM.EmissiveTexIdx = (EmIdx & 0xFFFFu) | (NormalIdx << 16u);
                    GM.ClearCoat = SrcMats[i].ClearCoatFactor;
                    GM.ClearCoatRoughness = SrcMats[i].ClearCoatRoughness;
                    GM.NormalScale = 1.0f;
                    Materials.push_back(GM);
                    MaterialEmissiveTexPaths.push_back(SrcMats[i].EmissiveTexturePath);
                }
            }

            // 3. Append ALL ClusterDAG clusters (Level 0..Root) 1:1 with ClusterLODInfos & BVHNodes.
            // Translucent clusters are kept as TriangleCount=0 placeholders so indices never drift!
            const TArray<FMeshlet>& SrcClusters = bUseDAG ? DAG.Clusters : LOD0.Meshlets;
            const TArray<uint32>& SrcDrawIdx    = bUseDAG ? DAG.ClusterDrawIndices : LOD0.MeshletDrawIndices;
            const uint32 Level0Count = bUseDAG ? DAG.Level0ClusterCount : static_cast<uint32>(LOD0.Meshlets.size());

            Meshlets.reserve(Meshlets.size() + SrcClusters.size());
            for (uint32 ci = 0; ci < static_cast<uint32>(SrcClusters.size()); ++ci)
            {
                const FMeshlet& ML = SrcClusters[ci];
                const uint32 LocalMatIdx = (ML.MaterialIndex < MatCount) ? ML.MaterialIndex : 0u;
                const bool bIsTranslucent = (!SrcMats.empty() && LocalMatIdx < SrcMats.size() && SrcMats[LocalMatIdx].IsTranslucent());
                const bool bIsLevel0 = (ci < Level0Count);

                FGPUMeshlet GML{};
                std::memcpy(GML.BoundsCenter, ML.BoundsCenter, sizeof(GML.BoundsCenter));
                GML.BoundsRadius = ML.BoundsRadius;
                std::memcpy(GML.ConeApex, ML.ConeApex, sizeof(GML.ConeApex));
                const bool bMatMasked = (!SrcMats.empty() && LocalMatIdx < SrcMats.size()) && SrcMats[LocalMatIdx].bAlphaMasked;
                const bool bMatDoubleSided = (!SrcMats.empty() && LocalMatIdx < SrcMats.size()) &&
                                             (SrcMats[LocalMatIdx].bDoubleSided || bMatMasked);
                GML.ConeCutoff = (bIsLevel0 && !bMatDoubleSided) ? ML.ConeCutoff : 1.0f;
                std::memcpy(GML.ConeAxis, ML.ConeAxis, sizeof(GML.ConeAxis));
                GML.FirstDrawIndex = BaseDrawIndex + ML.FirstDrawIndex;
                GML.MaterialIndex = Range.MaterialBase + LocalMatIdx;
                GML.FirstUniqueVertex = static_cast<uint32>(MeshletUniqueVerts.size());

                if (bIsTranslucent)
                {
                    GML.TriangleCount = 0u;
                    GML.VertexCount = 0u;
                    Meshlets.push_back(GML);
                    if (bUseDAG) ClusterLODInfos.push_back(DAG.ClusterLODInfos[ci]);
                    continue;
                }

                GML.TriangleCount = ML.TriangleCount;

                // Ensure MeshletLocalTris aligns with GML.FirstDrawIndex / 3
                const uint32 TargetFirstTri = GML.FirstDrawIndex / 3u;
                if (MeshletLocalTris.size() < TargetFirstTri)
                {
                    MeshletLocalTris.resize(TargetFirstTri, 0u);
                }
                uint32 LocalVertMap[256]{};
                uint32 LocalVertCount = 0;

                const bool bIsTriMasked = (!SrcMats.empty() && LocalMatIdx < SrcMats.size() && SrcMats[LocalMatIdx].bAlphaMasked);
                if (bIsLevel0 && bIsTriMasked)
                {
                    Range.bHasAlphaMasked = true;
                }
                for (uint32 t = 0; t < ML.TriangleCount; ++t)
                {
                    const uint32 BaseIdx = ML.FirstDrawIndex + t * 3u;
                    if (BaseIdx + 2u < SrcDrawIdx.size())
                    {
                        const uint32 I0 = SrcDrawIdx[BaseIdx + 0u];
                        const uint32 I1 = SrcDrawIdx[BaseIdx + 1u];
                        const uint32 I2 = SrcDrawIdx[BaseIdx + 2u];
                        if (bIsLevel0)
                        {
                            if (bIsTriMasked)
                            {
                                ModelMaskedIdx.push_back(I0);
                                ModelMaskedIdx.push_back(I1);
                                ModelMaskedIdx.push_back(I2);
                                ModelMaskedMat.push_back(GML.MaterialIndex);
                            }
                            else
                            {
                                ModelOpaqueIdx.push_back(I0);
                                ModelOpaqueIdx.push_back(I1);
                                ModelOpaqueIdx.push_back(I2);
                                ModelOpaqueMat.push_back(GML.MaterialIndex);
                            }
                        }

                        auto FindOrAddLocal = [&](uint32 VIdx) -> uint32
                        {
                            for (uint32 u = 0; u < LocalVertCount; ++u)
                            {
                                if (LocalVertMap[u] == VIdx) return u;
                            }
                            if (LocalVertCount < 256u)
                            {
                                const uint32 Slot = LocalVertCount++;
                                LocalVertMap[Slot] = VIdx;
                                MeshletUniqueVerts.push_back(VIdx);
                                return Slot;
                            }
                            return 0u;
                        };
                        const uint32 L0 = FindOrAddLocal(I0);
                        const uint32 L1 = FindOrAddLocal(I1);
                        const uint32 L2 = FindOrAddLocal(I2);
                        MeshletLocalTris.push_back(L0 | (L1 << 8u) | (L2 << 16u));
                    }
                }
                // M38-3 (SHD-01): Pack bAlphaMasked (bit 16) and bDoubleSided (bit 17) into VertexCount high bits
                GML.VertexCount = (LocalVertCount & 0xFFFFu) |
                                  (bMatMasked ? (1u << 16u) : 0u) |
                                  (bMatDoubleSided ? (1u << 17u) : 0u);
                Meshlets.push_back(GML);
                if (bUseDAG) ClusterLODInfos.push_back(DAG.ClusterLODInfos[ci]);
            }
            Range.MeshletCount = Level0Count;
            Range.TotalClusterCount = static_cast<uint32>(SrcClusters.size());

            if (bUseDAG)
            {
                // Rebase model BVH nodes into global BVHNodes pool
                const uint32 BaseBVHOffset = static_cast<uint32>(BVHNodes.size());
                Range.RootBVHNodeIndex = BaseBVHOffset;
                for (FGPUBVHNode N : DAG.BVHNodes)
                {
                    if ((N.ChildCount & 0x80000000u) != 0u)
                    {
                        N.ChildOffset += Range.MeshletOffset;
                    }
                    else
                    {
                        N.ChildOffset += BaseBVHOffset;
                    }
                    BVHNodes.push_back(N);
                }
                MaxBVHDepth = std::max(MaxBVHDepth, DAG.BVHNodes[0].Level + 1u);
            }

            Range.RTOpaqueFirstTri = static_cast<uint32>(RTOpaqueIndices.size() / 3u);
            Range.RTOpaqueTriCount = static_cast<uint32>(ModelOpaqueIdx.size() / 3u);
            if (!ModelOpaqueIdx.empty())
            {
                RTOpaqueIndices.insert(RTOpaqueIndices.end(), ModelOpaqueIdx.begin(), ModelOpaqueIdx.end());
                RTTriangleMaterials.insert(RTTriangleMaterials.end(), ModelOpaqueMat.begin(), ModelOpaqueMat.end());
            }

            Range.RTMaskedFirstTri = static_cast<uint32>(RTOpaqueIndices.size() / 3u);
            Range.RTMaskedTriCount = static_cast<uint32>(ModelMaskedIdx.size() / 3u);
            if (!ModelMaskedIdx.empty())
            {
                RTOpaqueIndices.insert(RTOpaqueIndices.end(), ModelMaskedIdx.begin(), ModelMaskedIdx.end());
                RTTriangleMaterials.insert(RTTriangleMaterials.end(), ModelMaskedMat.begin(), ModelMaskedMat.end());
            }

            UniqueModelRanges.push_back(Range);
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
        Inst.MaterialBase = Range.MaterialBase | (Proxy->bCastShadow ? 0u : 0x80000000u);
        Instances.push_back(Inst);
        InstanceBVHRoots.push_back(Range.RootBVHNodeIndex);
        if (Range.RTOpaqueTriCount > 0u)
        {
            RTInstanceInfos.emplace_back(Range.BaseVertex, Range.RTOpaqueFirstTri, Range.RTOpaqueTriCount, InstanceID);
            CachedRTInstanceBindings.push_back({ InstanceID, Range.ModelIndex, false });
        }
        if (Range.RTMaskedTriCount > 0u)
        {
            RTInstanceInfos.emplace_back(Range.BaseVertex, Range.RTMaskedFirstTri, Range.RTMaskedTriCount, InstanceID);
            CachedRTInstanceBindings.push_back({ InstanceID, Range.ModelIndex, true });
        }
        InstanceModelIndices.push_back(Range.ModelIndex);
        InstanceWorldMatrices.push_back(Proxy->LocalToWorld);
        InstanceProxies.push_back(Proxy.get());
        CachedLocalCenters.push_back(LocalCenter);
        CachedLocalRadii.push_back(LocalRadius);
        CachedMovedLastFrame.push_back(0u);
        CachedVisibleFlags.push_back(1u);
        CachedInstanceModelIndices.push_back(Range.ModelIndex);
        CachedWorldMatrices.push_back(Proxy->LocalToWorld);
        CachedInstanceHasEmissive.push_back(0u);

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
    const uint64 UVBytes = MeshletUniqueVerts.size() * sizeof(uint32);
    const uint64 LTBytes = MeshletLocalTris.size() * sizeof(uint32);
    const uint64 MLBytes = Meshlets.size() * sizeof(FGPUMeshlet);
    const uint64 InstBytes = Instances.size() * sizeof(FGPUSceneInstance);
    const uint64 MLInstBytes = MeshletInstances.size() * sizeof(FGPUMeshletInstance);
    const uint64 MatBytes = Materials.size() * sizeof(FGPUMaterialData);

    VertexPoolBuffer = RHI.CreateBuffer(
        { VBBytes, sizeof(FStaticMeshVertex),
          EBufferUsageFlags::VertexBuffer | EBufferUsageFlags::StorageBuffer |
          EBufferUsageFlags::ShaderDeviceAddress | EBufferUsageFlags::AccelerationStructureInput,
          "GPUScene_VertexPool" },
        Vertices.data());

    IndexPoolBuffer = RHI.CreateBuffer(
        { IBBytes, sizeof(uint32),
          EBufferUsageFlags::IndexBuffer | EBufferUsageFlags::StorageBuffer | EBufferUsageFlags::ShaderDeviceAddress,
          "GPUScene_IndexPool" },
        Indices.data());

    if (!MeshletUniqueVerts.empty())
    {
        MeshletUniqueVerticesBuffer = RHI.CreateBuffer(
            { UVBytes, sizeof(uint32), EBufferUsageFlags::StorageBuffer, "GPUScene_MeshletUniqueVerts" },
            MeshletUniqueVerts.data());
    }
    if (!MeshletLocalTris.empty())
    {
        MeshletLocalTrianglesBuffer = RHI.CreateBuffer(
            { LTBytes, sizeof(uint32), EBufferUsageFlags::StorageBuffer, "GPUScene_MeshletLocalTris" },
            MeshletLocalTris.data());
    }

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

    // Also create ClusterDAG & 4-ary BVH buffers for 3-stage GPU hierarchical culling
    if (!ClusterLODInfos.empty() && !BVHNodes.empty() && !InstanceBVHRoots.empty())
    {
        ClusterLODInfoBuffer = RHI.CreateBuffer(
            { ClusterLODInfos.size() * sizeof(FGPUClusterLODInfo), sizeof(FGPUClusterLODInfo),
              EBufferUsageFlags::StorageBuffer, "GPUScene_ClusterLODInfos" },
            ClusterLODInfos.data());
        BVHNodeBuffer = RHI.CreateBuffer(
            { BVHNodes.size() * sizeof(FGPUBVHNode), sizeof(FGPUBVHNode),
              EBufferUsageFlags::StorageBuffer, "GPUScene_BVHNodes" },
            BVHNodes.data());
        InstanceBVHRootBuffer = RHI.CreateBuffer(
            { InstanceBVHRoots.size() * sizeof(uint32), sizeof(uint32),
              EBufferUsageFlags::StorageBuffer, "GPUScene_InstanceBVHRoots" },
            InstanceBVHRoots.data());
        TotalBVHNodeCount = static_cast<uint32>(BVHNodes.size());
    }
    else
    {
        TotalBVHNodeCount = 0;
        MaxBVHDepth = 0;
    }

    MaterialBuffer = RHI.CreateBuffer(
        { MatBytes, sizeof(FGPUMaterialData),
          EBufferUsageFlags::StorageBuffer | EBufferUsageFlags::ShaderDeviceAddress,
          "GPUScene_Materials" },
        Materials.data());

    bHasAlphaMaskedMaterials = false;
    for (const auto& Mat : Materials)
    {
        if ((Mat.Flags & 1u) != 0u)
        {
            bHasAlphaMaskedMaterials = true;
            break;
        }
    }

    // M30-3: Always allocate per-instance material override buffers (even without RT) with OcclusionFade=1.0 default
    bHasActiveDitherOverrides = false;
    bHasActiveVisualOverrides = false;
    CachedOverrides.assign(std::max<size_t>(1, CachedInstances.size()), FInstanceMaterialOverrideGPU{});
    for (auto& Ov : CachedOverrides)
    {
        Ov.EffectParams[0] = 0.0f; // DissolveAmount
        Ov.EffectParams[1] = 1.0f; // OcclusionFade (opaque default)
        Ov.EffectParams[2] = 0.0f; // FogBias
        Ov.EffectParams[3] = 0.0f;
    }
    const uint64 OvBytes = static_cast<uint64>(CachedOverrides.size()) * sizeof(FInstanceMaterialOverrideGPU);
    for (uint32 s = 0; s < GMaxFramesInFlight; ++s)
    {
        InstanceOverrideBuffers[s] = RHI.CreateBuffer({
            OvBytes,
            sizeof(FInstanceMaterialOverrideGPU),
            EBufferUsageFlags::StorageBuffer | EBufferUsageFlags::TransferDst,
            FString("GPUScene_InstanceOverrides_") + std::to_string(s)
        }, CachedOverrides.data());
    }

    UniqueModelCount = static_cast<uint32>(ModelCache.size());
    UniqueMeshletCount = static_cast<uint32>(Meshlets.size());
    InstanceCount = static_cast<uint32>(Instances.size());
    MeshletInstanceCount = static_cast<uint32>(MeshletInstances.size());

    // Partition deduplicated meshlet clusters into fixed 128 KB Virtual Geometry Pages,
    // compress each 128 KB page via RFC LZ4, and launch multi-threaded FNaniteAsyncPageStreamer!
    AsyncPageStreamer.Stop();
    HostPageTableEntries.clear();
    HostPageLastTouchedFrame.clear();
    StagingRingCursor = 0;
    VirtualPageCount = 0;
    ResidentPageCount = 0;
    if (!Meshlets.empty())
    {
        TArray<FNanitePageTableEntryGPU> PageEntries;
        TArray<FNaniteCompressedClusterPage> CompressedPages;
        TArray<uint32> MeshletToPage(Meshlets.size(), 0u);
        const uint64 MaxResidentPages = std::max<uint64>(
            1ull, (static_cast<uint64>(StreamingPoolBudgetMB) * 1024ull * 1024ull) / kNaniteVirtualPageSizeBytes);

        TArray<uint8> RawPageScratch;
        RawPageScratch.reserve(kNaniteVirtualPageSizeBytes);

        for (const auto& MR : UniqueModelRanges)
        {
            const uint32 SpanClusters = std::max(MR.MeshletCount, MR.TotalClusterCount);
            if (SpanClusters == 0u) continue;
            uint32 CurOffset = MR.MeshletOffset;
            const uint32 EndOffset = MR.MeshletOffset + SpanClusters;
            while (CurOffset < EndOffset)
            {
                RawPageScratch.clear();
                uint32 PageClusters = 0u;
                bool bContainsCoarseRoot = false;
                while ((CurOffset + PageClusters) < EndOffset)
                {
                    const uint32 MIdx = CurOffset + PageClusters;
                    const auto& ML = Meshlets[MIdx];
                    const uint32 VCnt = (ML.VertexCount & 0xFFFFu);
                    const uint32 EstClusterBytes =
                        static_cast<uint32>(sizeof(FGPUMeshlet) + sizeof(FGPUClusterLODInfo)) +
                        VCnt * static_cast<uint32>(sizeof(FStaticMeshVertex)) +
                        ML.TriangleCount * 4u;
                    if (PageClusters > 0u && (RawPageScratch.size() + EstClusterBytes) > kNaniteVirtualPageSizeBytes)
                    {
                        break;
                    }
                    const uint8* MLPtr = reinterpret_cast<const uint8*>(&ML);
                    RawPageScratch.insert(RawPageScratch.end(), MLPtr, MLPtr + sizeof(FGPUMeshlet));
                    if (MIdx < ClusterLODInfos.size())
                    {
                        const uint8* LODPtr = reinterpret_cast<const uint8*>(&ClusterLODInfos[MIdx]);
                        RawPageScratch.insert(RawPageScratch.end(), LODPtr, LODPtr + sizeof(FGPUClusterLODInfo));
                        if (ClusterLODInfos[MIdx].ParentLODError >= 1e20f)
                        {
                            bContainsCoarseRoot = true;
                        }
                    }
                    const uint32 UvOff = ML.FirstUniqueVertex;
                    if ((UvOff + VCnt) <= MeshletUniqueVerts.size())
                    {
                        for (uint32 lv = 0; lv < VCnt; ++lv)
                        {
                            const uint32 GVertIdx = MR.BaseVertex + MeshletUniqueVerts[UvOff + lv];
                            if (GVertIdx < Vertices.size() && (RawPageScratch.size() + sizeof(FStaticMeshVertex)) <= kNaniteVirtualPageSizeBytes)
                            {
                                const uint8* VPtr = reinterpret_cast<const uint8*>(&Vertices[GVertIdx]);
                                RawPageScratch.insert(RawPageScratch.end(), VPtr, VPtr + sizeof(FStaticMeshVertex));
                            }
                        }
                    }
                    const uint32 LtWordOff = ML.FirstDrawIndex / 3u;
                    const uint32 TriWords = ML.TriangleCount;
                    if ((LtWordOff + TriWords) <= MeshletLocalTris.size() &&
                        (RawPageScratch.size() + TriWords * sizeof(uint32)) <= kNaniteVirtualPageSizeBytes)
                    {
                        const uint8* TPtr = reinterpret_cast<const uint8*>(MeshletLocalTris.data() + LtWordOff);
                        RawPageScratch.insert(RawPageScratch.end(), TPtr, TPtr + TriWords * sizeof(uint32));
                    }

                    MeshletToPage[MIdx] = static_cast<uint32>(PageEntries.size());
                    ++PageClusters;
                }
                if (RawPageScratch.empty())
                {
                    RawPageScratch.resize(64u, 0u);
                }

                const uint32 VPageIdx = static_cast<uint32>(PageEntries.size());
                const bool bIsTailRoot = ((CurOffset + PageClusters) == EndOffset) || bContainsCoarseRoot;
                // All uploaded scene geometry is already 100% resident in VRAM (VertexPool/IndexPool/MeshletBuffer);
                // keep every uploaded page marked resident so resident geometry is never falsely dropped/evicted.
                const bool bResident = true;

                FNanitePageTableEntryGPU PTE{};
                PTE.PhysicalPageIndex    = VPageIdx;
                PTE.FlagsAndHierarchyLvl = (bResident ? 1u : 0u) | (bIsTailRoot ? 2u : 0u);
                PTE.ClusterOffset        = CurOffset;
                PTE.ClusterCount         = PageClusters;
                if (bResident) ++ResidentPageCount;
                PageEntries.push_back(PTE);

                FNaniteCompressedClusterPage CPage;
                CPage.VirtualPageIndex  = VPageIdx;
                CPage.UncompressedSize  = static_cast<uint32>(RawPageScratch.size());
                CPage.ClusterOffset     = CurOffset;
                CPage.ClusterCount      = PageClusters;
                CPage.bRootPinned       = bIsTailRoot;
                CPage.CompressedPayload = FLZ4ClusterPageCodec::CompressBlock(RawPageScratch.data(), RawPageScratch.size());
                CompressedPages.push_back(std::move(CPage));

                CurOffset += PageClusters;
            }
        }

        VirtualPageCount = static_cast<uint32>(PageEntries.size());
        MaxPhysicalPagesCapacity = std::max<uint32>(VirtualPageCount + 8u, static_cast<uint32>(MaxResidentPages));
        HostPageTableEntries = PageEntries;
        HostPageLastTouchedFrame.assign(VirtualPageCount, 0ull);
        AsyncPageStreamer.Start(std::move(CompressedPages), 2u);

        ClusterPageTableBuffer = RHI.CreateBuffer(
            { static_cast<uint64>(VirtualPageCount) * sizeof(FNanitePageTableEntryGPU), sizeof(FNanitePageTableEntryGPU),
              EBufferUsageFlags::StorageBuffer | EBufferUsageFlags::TransferDst, "Nanite_128KB_ClusterPageTable" },
            PageEntries.data());
        MeshletVirtualPageBuffer = RHI.CreateBuffer(
            { static_cast<uint64>(MeshletToPage.size()) * sizeof(uint32), sizeof(uint32),
              EBufferUsageFlags::StorageBuffer, "Nanite_MeshletVirtualPageMap" },
            MeshletToPage.data());
        PageFaultQueueBuffer = RHI.CreateBuffer(
            { static_cast<uint64>(kMaxNanitePageFaultRequests) * sizeof(FNanitePageFaultRequestGPU), sizeof(FNanitePageFaultRequestGPU),
              EBufferUsageFlags::StorageBuffer | EBufferUsageFlags::TransferSrc, "Nanite_PageFaultPriorityQueue" });
        const uint32 ZeroFaultCnt = 0u;
        PageFaultCountBuffer = RHI.CreateBuffer(
            { 16, 4, EBufferUsageFlags::StorageBuffer | EBufferUsageFlags::TransferDst | EBufferUsageFlags::TransferSrc, "Nanite_PageFaultCount" },
            &ZeroFaultCnt);

        // 8-slot x 128 KB Ring Staging Upload Queue (1 MB CpuVisible | TransferSrc) + Resident Physical Page Pool
        PageStreamingStagingRingBuffer = RHI.CreateBuffer(
            { static_cast<uint64>(FNaniteAsyncPageStreamer::kStagingRingSlots) * kNaniteVirtualPageSizeBytes, 16,
              EBufferUsageFlags::StorageBuffer | EBufferUsageFlags::CpuVisible | EBufferUsageFlags::TransferSrc,
              "Nanite_128KB_StagingUploadRing" });
        const uint32 BoundedPhysPoolPages = std::min<uint32>(MaxPhysicalPagesCapacity, 64u);
        PageStreamingPhysicalPoolBuffer = RHI.CreateBuffer(
            { static_cast<uint64>(std::max(1u, BoundedPhysPoolPages)) * kNaniteVirtualPageSizeBytes, 16,
              EBufferUsageFlags::StorageBuffer | EBufferUsageFlags::TransferDst,
              "Nanite_128KB_PhysicalPagePool" });

        for (uint32 s = 0; s < GMaxFramesInFlight; ++s)
        {
            PageFaultReadbackBuffers[s] = RHI.CreateBuffer(
                { 64ull * sizeof(FNanitePageFaultRequestGPU), sizeof(FNanitePageFaultRequestGPU),
                  EBufferUsageFlags::TransferDst | EBufferUsageFlags::CpuVisible,
                  FString("Nanite_PageFaultReadback_") + std::to_string(s) });
            PageFaultCountReadbackBuffers[s] = RHI.CreateBuffer(
                { 16, 4, EBufferUsageFlags::TransferDst | EBufferUsageFlags::CpuVisible,
                  FString("Nanite_PageFaultCountReadback_") + std::to_string(s) },
                &ZeroFaultCnt);
            bPageFaultReadbackReady[s] = false;
        }

        auto& SCM = FShaderCompilerManager::Get();
        const auto ClrPF = SCM.CompileShader({ "/Features/Visibility/GPUDriven/NaniteClusterPageStreaming.usf", "ClearNanitePageFaultsCS", EShaderFrequency::Compute });
        const auto ResPF = SCM.CompileShader({ "/Features/Visibility/GPUDriven/NaniteClusterPageStreaming.usf", "ResolveNanitePageFaultsCS", EShaderFrequency::Compute });
        if (ClrPF.bSuccess && ResPF.bSuccess)
        {
            ClearPageFaultsPSO   = RHI.CreateComputePipelineState(RHI.CreateShader(EShaderFrequency::Compute, ClrPF.SpirvBytes, "ClearNanitePageFaultsCS",   "Nanite_ClearPageFaultsCS"),   "Nanite_ClearPageFaultsPSO");
            ResolvePageFaultsPSO = RHI.CreateComputePipelineState(RHI.CreateShader(EShaderFrequency::Compute, ResPF.SpirvBytes, "ResolveNanitePageFaultsCS", "Nanite_ResolvePageFaultsCS"), "Nanite_ResolvePageFaultsPSO");
        }
    }

    GpuPersistentBytes = VBBytes + IBBytes + UVBytes + LTBytes + MLBytes + InstBytes + MLInstBytes + MatBytes +
                         OvBytes * static_cast<uint64>(GMaxFramesInFlight);

    // Upload RayQuery triangle index / material / instance lookup buffers + BLAS/TLAS
    if (!RTOpaqueIndices.empty() && !RTInstanceInfos.empty())
    {
        const uint64 RTIdxBytes = RTOpaqueIndices.size() * sizeof(uint32);
        const uint64 RTMatBytes = RTTriangleMaterials.size() * sizeof(uint32);
        const uint64 RTInfoBytes = RTInstanceInfos.size() * sizeof(FRTInstanceInfo);

        RTIndexBuffer = RHI.CreateBuffer(
            { RTIdxBytes, sizeof(uint32),
              EBufferUsageFlags::StorageBuffer | EBufferUsageFlags::ShaderDeviceAddress | EBufferUsageFlags::AccelerationStructureInput,
              "GPUScene_RTIndices" },
            RTOpaqueIndices.data());
        RTTriangleMaterialBuffer = RHI.CreateBuffer(
            { RTMatBytes, sizeof(uint32),
              EBufferUsageFlags::StorageBuffer,
              "GPUScene_RTTriMaterials" },
            RTTriangleMaterials.data());
        RTInstanceInfoBuffer = RHI.CreateBuffer(
            { RTInfoBytes, sizeof(FRTInstanceInfo),
              EBufferUsageFlags::StorageBuffer,
              "GPUScene_RTInstanceInfos" },
            RTInstanceInfos.data());
        GpuPersistentBytes += RTIdxBytes + RTMatBytes + RTInfoBytes;

        if (RHI.GetCapabilities().bRayQuery && RTIndexBuffer && VertexPoolBuffer)
        {
            ModelBLASList.resize(UniqueModelRanges.size());
            ModelMaskedBLASList.resize(UniqueModelRanges.size());
            CachedModelHasAlphaMasked.resize(UniqueModelRanges.size(), 0u);
            for (size_t m = 0; m < UniqueModelRanges.size(); ++m)
            {
                const auto& R = UniqueModelRanges[m];
                CachedModelHasAlphaMasked[m] = (R.RTMaskedTriCount > 0u) ? 1u : 0u;
                if (R.VertexCount == 0) continue;

                if (R.RTOpaqueTriCount > 0u)
                {
                    FRHIBLASGeometryDesc OpaqueGeom;
                    OpaqueGeom.VertexBuffer = VertexPoolBuffer;
                    OpaqueGeom.VertexOffsetBytes = static_cast<uint64>(R.BaseVertex) * sizeof(FStaticMeshVertex);
                    OpaqueGeom.VertexStride = sizeof(FStaticMeshVertex);
                    OpaqueGeom.VertexCount = R.VertexCount;
                    OpaqueGeom.IndexBuffer = RTIndexBuffer;
                    OpaqueGeom.IndexOffsetBytes = static_cast<uint64>(R.RTOpaqueFirstTri) * 3ull * sizeof(uint32);
                    OpaqueGeom.TriangleCount = R.RTOpaqueTriCount;
                    OpaqueGeom.bOpaque = true;
                    ModelBLASList[m] = RHI.BuildBottomLevelAS(OpaqueGeom, "GPUScene_OpaqueBLAS_" + std::to_string(m));
                }

                if (R.RTMaskedTriCount > 0u)
                {
                    FRHIBLASGeometryDesc MaskedGeom;
                    MaskedGeom.VertexBuffer = VertexPoolBuffer;
                    MaskedGeom.VertexOffsetBytes = static_cast<uint64>(R.BaseVertex) * sizeof(FStaticMeshVertex);
                    MaskedGeom.VertexStride = sizeof(FStaticMeshVertex);
                    MaskedGeom.VertexCount = R.VertexCount;
                    MaskedGeom.IndexBuffer = RTIndexBuffer;
                    MaskedGeom.IndexOffsetBytes = static_cast<uint64>(R.RTMaskedFirstTri) * 3ull * sizeof(uint32);
                    MaskedGeom.TriangleCount = R.RTMaskedTriCount;
                    MaskedGeom.bOpaque = false;
                    ModelMaskedBLASList[m] = RHI.BuildBottomLevelAS(MaskedGeom, "GPUScene_MaskedBLAS_" + std::to_string(m));
                }
            }

            for (uint32 s = 0; s < GMaxFramesInFlight; ++s)
            {
                SkinnedRTInstBuffers[s] = RHI.CreateBuffer({
                    static_cast<uint64>(MaxSkinnedRTInstances) * sizeof(FSkinnedRTInstanceGPU),
                    sizeof(FSkinnedRTInstanceGPU),
                    EBufferUsageFlags::StorageBuffer | EBufferUsageFlags::CpuVisible,
                    FString("GPUScene_SkinnedRTInstances_") + std::to_string(s)
                });
                if (SkinnedRTInstBuffers[s])
                {
                    GpuPersistentBytes += SkinnedRTInstBuffers[s]->GetSize();
                }
            }
            for (const auto& B : ModelBLASList) { if (B) GpuPersistentBytes += B->GetStorageSizeBytes(); }
            for (const auto& B : ModelMaskedBLASList) { if (B) GpuPersistentBytes += B->GetStorageSizeBytes(); }

            TArray<FRHITLASInstanceDesc> TLASInstances;
            TLASInstances.reserve(CachedRTInstanceBindings.size());
            for (size_t rtIdx = 0; rtIdx < CachedRTInstanceBindings.size(); ++rtIdx)
            {
                const auto& Bind = CachedRTInstanceBindings[rtIdx];
                const auto& BLASVec = Bind.bMasked ? ModelMaskedBLASList : ModelBLASList;
                if (Bind.ModelIdx < BLASVec.size() && BLASVec[Bind.ModelIdx])
                {
                    FRHITLASInstanceDesc Desc;
                    Desc.BlasDeviceAddress = BLASVec[Bind.ModelIdx]->GetDeviceAddress();
                    Desc.CustomInstanceId = static_cast<uint32>(rtIdx);
                    Desc.Mask = 0xFFu;
                    Desc.WorldMatrix = InstanceWorldMatrices[Bind.SceneInstanceIdx];
                    TLASInstances.push_back(Desc);
                }
            }
            if (!TLASInstances.empty())
            {
                TLAS = RHI.BuildTopLevelAS(TLASInstances, "GPUScene_TLAS");
                if (TLAS)
                {
                    GpuPersistentBytes += TLAS->GetStorageSizeBytes();
                    TLASVersion = 1;
                    ActiveTLASSlot = 0;
                    for (uint32 s = 0; s < GMaxFramesInFlight; ++s)
                    {
                        TLASSlots[s] = TLAS;
                        SlotTLASVersion[s] = TLASVersion;
                        RHI.BindTopLevelAS(TLAS, s);
                    }
                }
            }
        }

        // Build 32x16x32 surface voxel albedo cache fallback for non-RT devices
        FVector BMin = Scene.SceneBounds.Min;
        FVector BMax = Scene.SceneBounds.Max;
        if (!Scene.SceneBounds.bIsValid || (BMax - BMin).SizeSquared() < 10.0f)
        {
            BMin = FVector(-1000.0f, -1000.0f, 0.0f);
            BMax = FVector(1000.0f, 1000.0f, 600.0f);
        }
        const FVector Pad = (BMax - BMin) * 0.05f;
        VoxelBoundsMin = BMin - Pad;
        VoxelBoundsMax = BMax + Pad;
        const FVector InvExtent(
            1.0f / std::max(VoxelBoundsMax.X - VoxelBoundsMin.X, 1.0f),
            1.0f / std::max(VoxelBoundsMax.Y - VoxelBoundsMin.Y, 1.0f),
            1.0f / std::max(VoxelBoundsMax.Z - VoxelBoundsMin.Z, 1.0f));

        constexpr uint32 TotalVoxels = VoxelGridDimX * VoxelGridDimY * VoxelGridDimZ;
        TArray<float> VoxelAccum(TotalVoxels * 4u, 0.0f);
        for (size_t i = 0; i < RTInstanceInfos.size(); ++i)
        {
            const auto& Info = RTInstanceInfos[i];
            const uint32 SceneInstIdx = Info.SceneInstanceIdx;
            const FMatrix& WMat = InstanceWorldMatrices[SceneInstIdx];
            const uint32 Step = std::max<uint32>(1u, Info.TriangleCount / 65536u);
            for (uint32 t = 0; t < Info.TriangleCount; t += Step)
            {
                const uint32 TriIdx = Info.RTFirstTriangle + t;
                const uint32 I0 = Info.BaseVertex + RTOpaqueIndices[TriIdx * 3u + 0u];
                const uint32 I1 = Info.BaseVertex + RTOpaqueIndices[TriIdx * 3u + 1u];
                const uint32 I2 = Info.BaseVertex + RTOpaqueIndices[TriIdx * 3u + 2u];
                const auto& V0 = Vertices[I0];
                const auto& V1 = Vertices[I1];
                const auto& V2 = Vertices[I2];
                const FVector LocalC(
                    (V0.Position[0] + V1.Position[0] + V2.Position[0]) * (1.0f / 3.0f),
                    (V0.Position[1] + V1.Position[1] + V2.Position[1]) * (1.0f / 3.0f),
                    (V0.Position[2] + V1.Position[2] + V2.Position[2]) * (1.0f / 3.0f));
                const FVector WC = WMat.TransformPosition(LocalC);
                const int32 VX = std::clamp(static_cast<int32>((WC.X - VoxelBoundsMin.X) * InvExtent.X * VoxelGridDimX), 0, static_cast<int32>(VoxelGridDimX) - 1);
                const int32 VY = std::clamp(static_cast<int32>((WC.Y - VoxelBoundsMin.Y) * InvExtent.Y * VoxelGridDimY), 0, static_cast<int32>(VoxelGridDimY) - 1);
                const int32 VZ = std::clamp(static_cast<int32>((WC.Z - VoxelBoundsMin.Z) * InvExtent.Z * VoxelGridDimZ), 0, static_cast<int32>(VoxelGridDimZ) - 1);
                const size_t Off = (static_cast<size_t>(VX) + static_cast<size_t>(VY) * VoxelGridDimX + static_cast<size_t>(VZ) * VoxelGridDimX * VoxelGridDimY) * 4u;
                const uint32 MatIdx = RTTriangleMaterials[TriIdx];
                const auto& Mat = (MatIdx < Materials.size()) ? Materials[MatIdx] : FGPUMaterialData{};
                VoxelAccum[Off + 0u] += Mat.BaseColor[0] + Mat.EmissiveColor[0];
                VoxelAccum[Off + 1u] += Mat.BaseColor[1] + Mat.EmissiveColor[1];
                VoxelAccum[Off + 2u] += Mat.BaseColor[2] + Mat.EmissiveColor[2];
                VoxelAccum[Off + 3u] += 1.0f;
            }
        }
        uint32 OccupiedCount = 0;
        for (uint32 v = 0; v < TotalVoxels; ++v)
        {
            const float Cnt = VoxelAccum[v * 4u + 3u];
            if (Cnt > 0.0f)
            {
                const float Inv = 1.0f / Cnt;
                VoxelAccum[v * 4u + 0u] *= Inv;
                VoxelAccum[v * 4u + 1u] *= Inv;
                VoxelAccum[v * 4u + 2u] *= Inv;
                VoxelAccum[v * 4u + 3u] = 1.0f;
                ++OccupiedCount;
            }
        }
        const uint64 VoxelBytes = static_cast<uint64>(VoxelAccum.size() * sizeof(float));
        VoxelGridBuffer = RHI.CreateBuffer(
            { VoxelBytes, 16, EBufferUsageFlags::StorageBuffer, "GPUScene_VoxelGrid" },
            VoxelAccum.data());
        bHasVoxelGridData = (VoxelGridBuffer != nullptr && OccupiedCount > 0);
        GpuPersistentBytes += VoxelBytes;

        // Build world-space power-weighted emissive triangle CDF table for explicit NEE / ReSTIR GI.
        // Collect ALL significant emissive triangles (skipping faint ambient-tint materials like Ke=0.01 glass)
        // and only cap to 65,536 sorted by power descending so streetlamps/string lights are never evicted.
        constexpr uint32 MaxEmissiveTriangles = 65536u;
        constexpr float MinEmissiveLuma = 0.08f;
        TArray<FGPUEmissiveTriangle> EmissiveTris;
        TArray<FGPUEmissiveSourceTriangle> EmissiveSrcTris;
        TArray<uint32> EmissiveOrigTriIndices;
        TMap<FString, TSharedPtr<UTexture2D>> EmTexCache;
        auto SampleEmissiveTexRGB = [&](const UTexture2D& Tex, float U, float V, float OutRGB[3])
        {
            if (Tex.Width == 0 || Tex.Height == 0 || Tex.PixelsRGBA8.size() < static_cast<size_t>(Tex.Width) * Tex.Height * 4u)
            {
                OutRGB[0] = OutRGB[1] = OutRGB[2] = 0.0f;
                return;
            }
            float FU = U - std::floor(U);
            float FV = V - std::floor(V);
            const uint32 PX = std::min(static_cast<uint32>(FU * static_cast<float>(Tex.Width)), Tex.Width - 1u);
            const uint32 PY = std::min(static_cast<uint32>(FV * static_cast<float>(Tex.Height)), Tex.Height - 1u);
            const size_t Off = (static_cast<size_t>(PY) * Tex.Width + PX) * 4u;
            OutRGB[0] = std::pow(static_cast<float>(Tex.PixelsRGBA8[Off + 0u]) / 255.0f, 2.2f);
            OutRGB[1] = std::pow(static_cast<float>(Tex.PixelsRGBA8[Off + 1u]) / 255.0f, 2.2f);
            OutRGB[2] = std::pow(static_cast<float>(Tex.PixelsRGBA8[Off + 2u]) / 255.0f, 2.2f);
        };
        for (size_t i = 0; i < RTInstanceInfos.size(); ++i)
        {
            const auto& Info = RTInstanceInfos[i];
            const uint32 SceneInstIdx = Info.SceneInstanceIdx;
            const FMatrix& WMat = InstanceWorldMatrices[SceneInstIdx];
            for (uint32 t = 0; t < Info.TriangleCount; ++t)
            {
                const uint32 TriIdx = Info.RTFirstTriangle + t;
                const uint32 MatIdx = RTTriangleMaterials[TriIdx];
                if (MatIdx >= Materials.size()) continue;
                const auto& Mat = Materials[MatIdx];

                const uint32 I0 = Info.BaseVertex + RTOpaqueIndices[TriIdx * 3u + 0u];
                const uint32 I1 = Info.BaseVertex + RTOpaqueIndices[TriIdx * 3u + 1u];
                const uint32 I2 = Info.BaseVertex + RTOpaqueIndices[TriIdx * 3u + 2u];
                const auto& V0 = Vertices[I0];
                const auto& V1 = Vertices[I1];
                const auto& V2 = Vertices[I2];

                float EffEmissive[3] = { Mat.EmissiveColor[0], Mat.EmissiveColor[1], Mat.EmissiveColor[2] };
                if ((Mat.EmissiveTexIdx & 0xFFFFu) != 0xFFFFu)
                {
                    if (MatIdx >= MaterialEmissiveTexPaths.size() || MaterialEmissiveTexPaths[MatIdx].empty())
                    {
                        continue;
                    }
                    const FString& TexPath = MaterialEmissiveTexPaths[MatIdx];
                    auto It = EmTexCache.find(TexPath);
                    if (It == EmTexCache.end())
                    {
                        auto Loaded = FTextureImporter::LoadTextureRGBA8(TexPath, true);
                        It = EmTexCache.emplace(TexPath, Loaded).first;
                    }
                    if (!It->second)
                    {
                        continue;
                    }
                    const float CU = (V0.UV[0] + V1.UV[0] + V2.UV[0]) * (1.0f / 3.0f);
                    const float CV = (V0.UV[1] + V1.UV[1] + V2.UV[1]) * (1.0f / 3.0f);
                    float S0[3], S1[3], S2[3], SC[3];
                    SampleEmissiveTexRGB(*It->second, V0.UV[0], V0.UV[1], S0);
                    SampleEmissiveTexRGB(*It->second, V1.UV[0], V1.UV[1], S1);
                    SampleEmissiveTexRGB(*It->second, V2.UV[0], V2.UV[1], S2);
                    SampleEmissiveTexRGB(*It->second, CU, CV, SC);
                    EffEmissive[0] *= (S0[0] + S1[0] + S2[0] + SC[0]) * 0.25f;
                    EffEmissive[1] *= (S0[1] + S1[1] + S2[1] + SC[1]) * 0.25f;
                    EffEmissive[2] *= (S0[2] + S1[2] + S2[2] + SC[2]) * 0.25f;
                }

                const float EmLum = 0.2126f * EffEmissive[0] + 0.7152f * EffEmissive[1] + 0.0722f * EffEmissive[2];
                if (EmLum < MinEmissiveLuma) continue;

                const FVector WV0 = WMat.TransformPosition(FVector(V0.Position[0], V0.Position[1], V0.Position[2]));
                const FVector WV1 = WMat.TransformPosition(FVector(V1.Position[0], V1.Position[1], V1.Position[2]));
                const FVector WV2 = WMat.TransformPosition(FVector(V2.Position[0], V2.Position[1], V2.Position[2]));
                const float Area = 0.5f * FVector::CrossProduct(WV1 - WV0, WV2 - WV0).Size();
                if (Area <= 1e-3f) continue;

                FGPUEmissiveTriangle E{};
                E.V0 = { WV0.X, WV0.Y, WV0.Z };
                E.Area = Area;
                E.V1 = { WV1.X, WV1.Y, WV1.Z };
                E.CumulativeCDF = 0.0f;
                E.V2 = { WV2.X, WV2.Y, WV2.Z };
                E.Power = Area * EmLum;
                E.Emissive = { EffEmissive[0], EffEmissive[1], EffEmissive[2] };
                E.TotalPower = 0.0f;
                EmissiveTris.push_back(E);

                FGPUEmissiveSourceTriangle S{};
                S.LocalV0 = { V0.Position[0], V0.Position[1], V0.Position[2] };
                S.InstanceID = SceneInstIdx;
                S.LocalV1 = { V1.Position[0], V1.Position[1], V1.Position[2] };
                S.LocalV2 = { V2.Position[0], V2.Position[1], V2.Position[2] };
                S.Emissive = { EffEmissive[0], EffEmissive[1], EffEmissive[2] };
                EmissiveSrcTris.push_back(S);
                EmissiveOrigTriIndices.push_back(TriIdx);
            }
        }
        if (EmissiveTris.size() > MaxEmissiveTriangles)
        {
            TArray<uint32> Order(EmissiveTris.size());
            for (uint32 idx = 0; idx < static_cast<uint32>(Order.size()); ++idx) Order[idx] = idx;
            std::partial_sort(
                Order.begin(),
                Order.begin() + MaxEmissiveTriangles,
                Order.end(),
                [&](uint32 A, uint32 B) { return EmissiveTris[A].Power > EmissiveTris[B].Power; });
            TArray<FGPUEmissiveTriangle> TopTris;
            TArray<FGPUEmissiveSourceTriangle> TopSrcs;
            TArray<uint32> TopOrigIdx;
            TopTris.reserve(MaxEmissiveTriangles);
            TopSrcs.reserve(MaxEmissiveTriangles);
            TopOrigIdx.reserve(MaxEmissiveTriangles);
            for (uint32 k = 0; k < MaxEmissiveTriangles; ++k)
            {
                TopTris.push_back(EmissiveTris[Order[k]]);
                TopSrcs.push_back(EmissiveSrcTris[Order[k]]);
                TopOrigIdx.push_back(EmissiveOrigTriIndices[Order[k]]);
            }
            EmissiveTris.swap(TopTris);
            EmissiveSrcTris.swap(TopSrcs);
            EmissiveOrigTriIndices.swap(TopOrigIdx);
        }
        for (const auto& S : EmissiveSrcTris)
        {
            if (S.InstanceID < CachedInstanceHasEmissive.size())
            {
                CachedInstanceHasEmissive[S.InstanceID] = 1u;
            }
        }
        float TotalEmPower = 0.0f;
        for (auto& E : EmissiveTris)
        {
            TotalEmPower += E.Power;
            E.CumulativeCDF = TotalEmPower;
        }
        EmissiveTriangleBuffer.reset();
        EmissiveSourceBuffer.reset();
        EmissiveBlockSumsBuffer.reset();
        RTTriangleEmissiveIndexBuffer.reset();
        EmissiveTriangleCount = 0;
        if (!EmissiveTris.empty() && TotalEmPower > 1e-5f)
        {
            const float InvTotal = 1.0f / TotalEmPower;
            for (auto& E : EmissiveTris)
            {
                E.CumulativeCDF *= InvTotal;
                E.TotalPower = TotalEmPower;
            }
            EmissiveTris.back().CumulativeCDF = 1.0f;
            const uint64 EmBytes = static_cast<uint64>(EmissiveTris.size() * sizeof(FGPUEmissiveTriangle));
            EmissiveTriangleBuffer = RHI.CreateBuffer(
                { EmBytes, sizeof(FGPUEmissiveTriangle), EBufferUsageFlags::StorageBuffer, "GPUScene_EmissiveTriangles" },
                EmissiveTris.data());
            const uint64 SrcBytes = static_cast<uint64>(EmissiveSrcTris.size() * sizeof(FGPUEmissiveSourceTriangle));
            EmissiveSourceBuffer = RHI.CreateBuffer(
                { SrcBytes, sizeof(FGPUEmissiveSourceTriangle), EBufferUsageFlags::StorageBuffer, "GPUScene_EmissiveSource" },
                EmissiveSrcTris.data());
            const uint64 BlockBytes = 257ull * sizeof(float);
            EmissiveBlockSumsBuffer = RHI.CreateBuffer(
                { BlockBytes, sizeof(float), EBufferUsageFlags::StorageBuffer, "GPUScene_EmissiveBlockSums" });

            const uint32 TotalRTTriCount = static_cast<uint32>(RTOpaqueIndices.size() / 3u);
            TArray<uint32> EmLookup(std::max<uint32>(1u, TotalRTTriCount), UINT32_MAX);
            for (uint32 k = 0; k < static_cast<uint32>(EmissiveOrigTriIndices.size()); ++k)
            {
                const uint32 OrigTri = EmissiveOrigTriIndices[k];
                if (OrigTri < EmLookup.size())
                {
                    EmLookup[OrigTri] = k;
                }
            }
            const uint64 LookupBytes = static_cast<uint64>(EmLookup.size() * sizeof(uint32));
            RTTriangleEmissiveIndexBuffer = RHI.CreateBuffer(
                { LookupBytes, sizeof(uint32), EBufferUsageFlags::StorageBuffer, "GPUScene_RTTriEmissiveLookup" },
                EmLookup.data());
            if (EmissiveTriangleBuffer)
            {
                EmissiveTriangleCount = static_cast<uint32>(EmissiveTris.size());
                GpuPersistentBytes += EmBytes + SrcBytes + BlockBytes + LookupBytes;
            }
        }
    }

    UNICORN_LOG(LogRDG, Display,
        "FGPUScene 分模型去重上传完成 | 唯一模型=%u | 唯一Meshlet=%u | 场景实例=%u | 簇实例=%u | 顶点=%zu | 展开索引=%zu | 材质=%zu | TLAS=%s | Voxel=%s | 自发光三角=%u | 持久显存=%.2f KB",
        UniqueModelCount, UniqueMeshletCount, InstanceCount, MeshletInstanceCount,
        Vertices.size(), Indices.size(), Materials.size(),
        TLAS ? "YES" : "NO",
        bHasVoxelGridData ? "32x16x32" : "NO",
        EmissiveTriangleCount,
        static_cast<double>(GpuPersistentBytes) / 1024.0);
}

bool FGPUScene::UpdateInstanceTransformCpu(
    FGPUSceneInstance& Inst,
    const FVector& LocalCenter,
    float LocalRadius,
    bool bVisible,
    const FMatrix& LocalToWorld,
    uint8& InOutMovedLastFrame,
    bool* OutTLASDirty)
{
    if (!bVisible)
    {
        bool bChanged = false;
        if (Inst.WorldBoundsSphere[3] >= 0.0f)
        {
            std::memset(Inst.WorldMatrix, 0, sizeof(Inst.WorldMatrix));
            std::memset(Inst.PrevWorldMatrix, 0, sizeof(Inst.PrevWorldMatrix));
            Inst.WorldBoundsSphere[3] = -1.0f;
            bChanged = true;
            if (OutTLASDirty) *OutTLASDirty = true;
        }
        InOutMovedLastFrame = 0u;
        return bChanged;
    }

    const bool bMatChanged = std::memcmp(Inst.WorldMatrix, LocalToWorld.Data(), sizeof(Inst.WorldMatrix)) != 0;
    const bool bWasHidden = (Inst.WorldBoundsSphere[3] < 0.0f);
    if (bMatChanged || bWasHidden)
    {
        std::memcpy(Inst.PrevWorldMatrix, bWasHidden ? LocalToWorld.Data() : Inst.WorldMatrix, sizeof(Inst.PrevWorldMatrix));
        std::memcpy(Inst.WorldMatrix, LocalToWorld.Data(), sizeof(Inst.WorldMatrix));
        const FVector WC = LocalToWorld.TransformPosition(LocalCenter);
        const float WR = LocalRadius * ComputeMaxScale(LocalToWorld) * 1.05f;
        Inst.WorldBoundsSphere[0] = WC.X;
        Inst.WorldBoundsSphere[1] = WC.Y;
        Inst.WorldBoundsSphere[2] = WC.Z;
        Inst.WorldBoundsSphere[3] = WR;
        InOutMovedLastFrame = (!bWasHidden && bMatChanged) ? 1u : 0u; // UE 5.9: zero MV spike on !bVisible -> bVisible first frame
        if (OutTLASDirty) *OutTLASDirty = true;
        return true;
    }

    // M21-1: Zero out ghost motion vector on the first frame after an object stops moving
    if (InOutMovedLastFrame != 0u)
    {
        std::memcpy(Inst.PrevWorldMatrix, Inst.WorldMatrix, sizeof(Inst.PrevWorldMatrix));
        InOutMovedLastFrame = 0u;
        return true;
    }
    return false;
}

bool FGPUScene::EnsureDynamicEmissivePipelines(FDynamicRHI& RHI)
{
    if (EmissiveTransformPSO && EmissiveBlockScanPSO && EmissiveGlobalScanPSO && EmissiveNormalizePSO)
    {
        return true;
    }
    auto& SCM = FShaderCompilerManager::Get();
    auto LoadCS = [&](const char* Entry, const char* Name) -> FRHIComputePipelineStateRef
    {
        auto Out = SCM.CompileShader({ "/Engine/Common/EmissiveTableUpdate.usf", Entry, EShaderFrequency::Compute });
        if (!Out.bSuccess) return nullptr;
        auto Sh = RHI.CreateShader(EShaderFrequency::Compute, Out.SpirvBytes, Entry, Name);
        return Sh ? RHI.CreateComputePipelineState(Sh, Name) : nullptr;
    };
    EmissiveTransformPSO  = LoadCS("TransformAndPowerCS", "Emissive_TransformPSO");
    EmissiveBlockScanPSO  = LoadCS("PrefixSumBlockCS",    "Emissive_BlockScanPSO");
    EmissiveGlobalScanPSO = LoadCS("ScanBlockSumsCS",     "Emissive_GlobalScanPSO");
    EmissiveNormalizePSO  = LoadCS("NormalizeCdfCS",      "Emissive_NormalizePSO");
    return EmissiveTransformPSO && EmissiveBlockScanPSO && EmissiveGlobalScanPSO && EmissiveNormalizePSO;
}

bool FGPUScene::EnsureInstanceScatterPipeline(FDynamicRHI& RHI)
{
    if (InstanceScatterPSO)
    {
        return true;
    }
    auto Out = FShaderCompilerManager::Get().CompileShader({ "/Engine/Common/GPUSceneUpdateScatter.usf", "ScatterDirtyInstancesCS", EShaderFrequency::Compute });
    if (!Out.bSuccess)
    {
        return false;
    }
    auto Sh = RHI.CreateShader(EShaderFrequency::Compute, Out.SpirvBytes, "ScatterDirtyInstancesCS", "GPUScene_ScatterCS");
    InstanceScatterPSO = Sh ? RHI.CreateComputePipelineState(Sh, "GPUScene_ScatterPSO") : nullptr;
    return InstanceScatterPSO != nullptr;
}

bool FGPUScene::SyncInstanceTransforms(FRHICommandList& Cmd, const FScene& Scene, bool* OutTLASDirty, bool* OutEmissiveDirty, FDynamicRHI* OptionalRHI)
{
    if (OutTLASDirty) *OutTLASDirty = false;
    if (OutEmissiveDirty) *OutEmissiveDirty = false;
    if (!InstanceBuffer || CachedInstances.empty() || Scene.Primitives.size() < CachedInstances.size())
    {
        return false;
    }

    bool bDirty = false;
    bool bTLASDirty = false;
    bool bEmissiveDirty = false;
    TArray<FGPUSceneDirtyInstanceGPU> DirtyRecords;
    for (size_t i = 0; i < CachedInstances.size(); ++i)
    {
        const auto& Proxy = Scene.Primitives[i];
        if (!Proxy) continue;
        bool bInstTLAS = false;
        bool bChanged = UpdateInstanceTransformCpu(
            CachedInstances[i],
            CachedLocalCenters[i],
            CachedLocalRadii[i],
            Proxy->bVisible,
            Proxy->LocalToWorld,
            CachedMovedLastFrame[i],
            &bInstTLAS);
        const uint32 DesiredNoCastFlag = Proxy->bCastShadow ? 0u : 0x80000000u;
        if ((CachedInstances[i].MaterialBase & 0x80000000u) != DesiredNoCastFlag)
        {
            CachedInstances[i].MaterialBase = (CachedInstances[i].MaterialBase & 0x7FFFFFFFu) | DesiredNoCastFlag;
            bChanged = true;
        }
        if (bChanged)
        {
            bDirty = true;
            FGPUSceneDirtyInstanceGPU Rec{};
            Rec.TargetInstanceSlot = static_cast<uint32>(i);
            Rec.DirtyFlags = bInstTLAS ? 3u : 1u;
            Rec.Payload = CachedInstances[i];
            DirtyRecords.push_back(Rec);
            if (bInstTLAS)
            {
                bTLASDirty = true;
                CachedVisibleFlags[i] = Proxy->bVisible ? 1u : 0u;
                CachedWorldMatrices[i] = Proxy->LocalToWorld;
                if (i < CachedInstanceHasEmissive.size() && CachedInstanceHasEmissive[i] != 0u)
                {
                    bEmissiveDirty = true;
                }
            }
        }
    }

    if (bDirty)
    {
        const uint32 ActiveSlot = ActiveTLASSlot % GMaxFramesInFlight;
        const bool bUseSparseScatter = (OptionalRHI != nullptr) &&
                                       !DirtyRecords.empty() &&
                                       (DirtyRecords.size() * 4u < CachedInstances.size()) &&
                                       EnsureInstanceScatterPipeline(*OptionalRHI);
        if (bUseSparseScatter)
        {
            const uint64 NeededBytes = static_cast<uint64>(DirtyRecords.size()) * sizeof(FGPUSceneDirtyInstanceGPU);
            if (!DirtyInstanceUploadBuffers[ActiveSlot] || DirtyInstanceUploadBuffers[ActiveSlot]->GetSize() < NeededBytes)
            {
                const uint64 AllocCap = std::max<uint64>(NeededBytes * 2ull, 64ull * sizeof(FGPUSceneDirtyInstanceGPU));
                DirtyInstanceUploadBuffers[ActiveSlot] = OptionalRHI->CreateBuffer({
                    AllocCap,
                    sizeof(FGPUSceneDirtyInstanceGPU),
                    EBufferUsageFlags::StorageBuffer | EBufferUsageFlags::CpuVisible | EBufferUsageFlags::TransferDst,
                    FString("GPUScene_DirtyScatter_") + std::to_string(ActiveSlot)
                });
            }
            if (DirtyInstanceUploadBuffers[ActiveSlot])
            {
                Cmd.UpdateBuffer(DirtyInstanceUploadBuffers[ActiveSlot], DirtyRecords.data(), NeededBytes);
                struct FGPUSceneScatterPC { uint32 DirtyBufIdx; uint32 DstInstanceBufUavIdx; uint32 DirtyCount; uint32 MaxInstanceCapacity; } SPC{};
                SPC.DirtyBufIdx          = DirtyInstanceUploadBuffers[ActiveSlot]->GetBindlessIndex();
                SPC.DstInstanceBufUavIdx = InstanceBuffer->GetBindlessIndex();
                SPC.DirtyCount           = static_cast<uint32>(DirtyRecords.size());
                SPC.MaxInstanceCapacity  = static_cast<uint32>(CachedInstances.size());
                Cmd.TransitionBuffer(InstanceBuffer, ERHIAccess::SRVCompute, ERHIAccess::UAVCompute);
                Cmd.SetComputePipeline(InstanceScatterPSO);
                Cmd.SetPushConstants(&SPC, sizeof(SPC));
                Cmd.Dispatch((SPC.DirtyCount + 63u) / 64u, 1u, 1u);
                Cmd.TransitionBuffer(InstanceBuffer, ERHIAccess::UAVCompute, ERHIAccess::SRVCompute);
            }
            else
            {
                Cmd.UpdateBuffer(InstanceBuffer, CachedInstances.data(), CachedInstances.size() * sizeof(FGPUSceneInstance));
            }
        }
        else
        {
            Cmd.UpdateBuffer(InstanceBuffer, CachedInstances.data(), CachedInstances.size() * sizeof(FGPUSceneInstance));
        }
    }

    // M37-4 (VIS-05): Per-slot incremental dynamic material override updates (preserves GMaxFramesInFlight isolation)
    if (!CachedInstances.empty())
    {
        if (CachedOverrides.size() != CachedInstances.size())
        {
            CachedOverrides.assign(CachedInstances.size(), FInstanceMaterialOverrideGPU{});
            for (auto& OvDef : CachedOverrides)
            {
                OvDef.EffectParams[1] = 1.0f;
            }
            for (uint32 s = 0; s < GMaxFramesInFlight; ++s)
            {
                DirtyOverrideIndices[s].clear();
            }
        }
        const uint32 ActiveSlot = ActiveTLASSlot % GMaxFramesInFlight;
        for (size_t i = 0; i < CachedInstances.size(); ++i)
        {
            const auto& Proxy = Scene.Primitives[i];
            if (!Proxy) continue;
            const auto& Ov = Proxy->MaterialOverride;
            auto& Dst = CachedOverrides[i];
            const float NextHit[4]    = { Ov.HitFlashColor.X, Ov.HitFlashColor.Y, Ov.HitFlashColor.Z, Ov.HitFlashStrength };
            const float NextRim[4]    = { Ov.RimEmissiveColor.X, Ov.RimEmissiveColor.Y, Ov.RimEmissiveColor.Z, Ov.RimEmissiveStrength };
            const float NextParams[4] = { Ov.DissolveAmount, Ov.OcclusionFade, Ov.FogBias, 0.0f };
            const bool bOvChanged = (std::memcmp(Dst.HitFlashColorAndStrength, NextHit, sizeof(NextHit)) != 0) ||
                                    (std::memcmp(Dst.RimColorAndStrength, NextRim, sizeof(NextRim)) != 0) ||
                                    (std::memcmp(Dst.EffectParams, NextParams, sizeof(NextParams)) != 0);
            if (bOvChanged)
            {
                std::memcpy(Dst.HitFlashColorAndStrength, NextHit, sizeof(NextHit));
                std::memcpy(Dst.RimColorAndStrength, NextRim, sizeof(NextRim));
                std::memcpy(Dst.EffectParams, NextParams, sizeof(NextParams));
                const uint32 InstIdx = static_cast<uint32>(i);
                for (uint32 s = 0; s < GMaxFramesInFlight; ++s)
                {
                    auto& List = DirtyOverrideIndices[s];
                    if (std::find(List.begin(), List.end(), InstIdx) == List.end())
                    {
                        List.push_back(InstIdx);
                    }
                }
            }
        }
        // Only write the current frame's slot buffer — never overwrite in-flight slots
        if (InstanceOverrideBuffers[ActiveSlot] && !DirtyOverrideIndices[ActiveSlot].empty())
        {
            for (uint32 InstIdx : DirtyOverrideIndices[ActiveSlot])
            {
                if (InstIdx < CachedOverrides.size())
                {
                    Cmd.UpdateBuffer(
                        InstanceOverrideBuffers[ActiveSlot],
                        &CachedOverrides[InstIdx],
                        sizeof(FInstanceMaterialOverrideGPU),
                        static_cast<uint64>(InstIdx) * sizeof(FInstanceMaterialOverrideGPU));
                }
            }
            DirtyOverrideIndices[ActiveSlot].clear();
        }
        bool bAnyDither = false;
        bool bAnyVisual = false;
        for (const auto& OvEntry : CachedOverrides)
        {
            const float EffectiveOpacity = OvEntry.EffectParams[1] * (1.0f - OvEntry.EffectParams[0]);
            if (EffectiveOpacity < 0.995f)
            {
                bAnyDither = true;
                bAnyVisual = true;
            }
            else if (OvEntry.HitFlashColorAndStrength[3] > 0.001f || OvEntry.RimColorAndStrength[3] > 0.001f)
            {
                bAnyVisual = true;
            }
        }
        bHasActiveDitherOverrides = bAnyDither;
        bHasActiveVisualOverrides = bAnyVisual;
    }
    if (OutTLASDirty) *OutTLASDirty = bTLASDirty;
    if (OutEmissiveDirty) *OutEmissiveDirty = bEmissiveDirty;
    return bDirty;
}

void FGPUScene::AddDynamicSyncToRDG(
    FRDGBuilder& Builder,
    FDynamicRHI& RHI,
    const FScene& Scene,
    TSpan<const FSkinnedRTInstanceInput> SkinnedInputs,
    uint64 FrameIndex)
{
    if (!InstanceBuffer || CachedInstances.empty())
    {
        return;
    }

    TArray<FRDGBufferUsage> BufferReads;
    BufferReads.reserve(SkinnedInputs.size());
    TArray<FSkinnedRTInstanceInput> InputsCopy(SkinnedInputs.begin(), SkinnedInputs.end());
    for (const auto& SIn : InputsCopy)
    {
        if (SIn.VertexBufferHandle.IsValid())
        {
            BufferReads.push_back({ SIn.VertexBufferHandle, ERHIAccess::SRVCompute });
        }
    }

    const uint32 Slot = static_cast<uint32>(FrameIndex % GMaxFramesInFlight);

    // M36-1 (RDG-01): Register dynamic GPUScene buffers into RDG so downstream passes declare explicit dependencies
    ClearFrameRDGHandles();
    TArray<FRDGBufferUsage> BufferWrites;
    if (InstanceBuffer)
    {
        FrameInstanceBufferHandle = Builder.RegisterExternalBuffer("GPUScene_InstanceBuffer", InstanceBuffer, ERHIAccess::SRVCompute);
        Builder.QueueBufferExtraction(FrameInstanceBufferHandle, ERHIAccess::SRVCompute);
        BufferWrites.push_back({ FrameInstanceBufferHandle, ERHIAccess::CopyDst });
    }
    if (EmissiveTriangleBuffer)
    {
        FrameEmissiveBufferHandle = Builder.RegisterExternalBuffer("GPUScene_EmissiveTriangles", EmissiveTriangleBuffer, ERHIAccess::SRVCompute);
        Builder.QueueBufferExtraction(FrameEmissiveBufferHandle, ERHIAccess::SRVCompute);
        BufferWrites.push_back({ FrameEmissiveBufferHandle, ERHIAccess::UAVCompute });
    }
    if (InstanceOverrideBuffers[Slot])
    {
        FrameOverrideBufferHandle = Builder.RegisterExternalBuffer("GPUScene_InstanceOverrides", InstanceOverrideBuffers[Slot], ERHIAccess::SRVGraphics);
        Builder.QueueBufferExtraction(FrameOverrideBufferHandle, ERHIAccess::SRVGraphics);
        BufferWrites.push_back({ FrameOverrideBufferHandle, ERHIAccess::CopyDst });
    }

    // M27-1: Lock ActiveTLASSlot and ActiveSkinnedRTCount during Setup (outside Execute lambda)
    // so downstream passes (ReSTIRGI / DDGI / PathTracing) capture the exact slot for this frame.
    ActiveTLASSlot = Slot;
    uint32 ValidSkinnedCount = 0;
    const uint32 SkinnedSetupCap = static_cast<uint32>(std::min<size_t>(InputsCopy.size(), MaxSkinnedRTInstances));
    for (uint32 k = 0; k < SkinnedSetupCap; ++k)
    {
        const auto& SIn = InputsCopy[k];
        if (SIn.VertexBuffer && SIn.IndexBuffer && SIn.VertexCount > 0 && SIn.TriangleCount > 0)
        {
            ++ValidSkinnedCount;
        }
    }
    ActiveSkinnedRTCount = ValidSkinnedCount;

    Builder.AddPass("GPUScene_DynamicSync", {}, {}, BufferReads, BufferWrites,
        [this, &RHI, &Scene, InputsCopy = std::move(InputsCopy), Slot](FRDGPassExecuteContext& Ctx)
    {
        auto& Cmd = Ctx.RHICmdList;
        PumpVirtualPageStreaming(&Cmd, Slot);
        bool bTLASDirty = false;
        bool bEmissiveDirty = false;
        SyncInstanceTransforms(Cmd, Scene, &bTLASDirty, &bEmissiveDirty, &RHI);

        if (bTLASDirty)
        {
            ++TLASVersion;
        }

        // Dynamic GPU emissive triangle CDF rebuild when an emissive instance moved/toggled
        if (bEmissiveDirty && EmissiveTriangleCount > 0 && EmissiveSourceBuffer && EmissiveTriangleBuffer && EmissiveBlockSumsBuffer &&
            EnsureDynamicEmissivePipelines(RHI))
        {
            const uint32 NumBlocks = (EmissiveTriangleCount + 255u) / 256u;
            FEmissiveUpdatePC PC{};
            PC.SourceBufIdx    = EmissiveSourceBuffer->GetBindlessIndex();
            PC.EmissiveBufIdx  = EmissiveTriangleBuffer->GetBindlessIndex();
            PC.InstanceBufIdx  = InstanceBuffer->GetBindlessIndex();
            PC.BlockSumsBufIdx = EmissiveBlockSumsBuffer->GetBindlessIndex();
            PC.TriCount        = EmissiveTriangleCount;
            PC.NumBlocks       = NumBlocks;

            Cmd.TransitionBuffer(EmissiveTriangleBuffer, ERHIAccess::SRVCompute, ERHIAccess::UAVCompute);
            Cmd.SetComputePipeline(EmissiveTransformPSO);
            Cmd.SetPushConstants(&PC, sizeof(PC));
            Cmd.Dispatch((EmissiveTriangleCount + 63u) / 64u, 1u, 1u);

            Cmd.TransitionBuffer(EmissiveTriangleBuffer, ERHIAccess::UAVCompute, ERHIAccess::UAVCompute);
            Cmd.SetComputePipeline(EmissiveBlockScanPSO);
            Cmd.SetPushConstants(&PC, sizeof(PC));
            Cmd.Dispatch(NumBlocks, 1u, 1u);

            Cmd.TransitionBuffer(EmissiveBlockSumsBuffer, ERHIAccess::UAVCompute, ERHIAccess::UAVCompute);
            Cmd.SetComputePipeline(EmissiveGlobalScanPSO);
            Cmd.SetPushConstants(&PC, sizeof(PC));
            Cmd.Dispatch(1u, 1u, 1u);

            Cmd.TransitionBuffer(EmissiveBlockSumsBuffer, ERHIAccess::UAVCompute, ERHIAccess::SRVCompute);
            Cmd.TransitionBuffer(EmissiveTriangleBuffer, ERHIAccess::UAVCompute, ERHIAccess::UAVCompute);
            Cmd.SetComputePipeline(EmissiveNormalizePSO);
            Cmd.SetPushConstants(&PC, sizeof(PC));
            Cmd.Dispatch(NumBlocks, 1u, 1u);
            Cmd.TransitionBuffer(EmissiveTriangleBuffer, ERHIAccess::UAVCompute, ERHIAccess::SRVCompute);
        }

        // Dynamic TLAS & skeletal BLAS refit (rotated per frame slot so in-flight GPU work is never overwritten)
        if (RHI.GetCapabilities().bRayQuery && HasAccelerationStructure())
        {
            const bool bNeedSkinned = !InputsCopy.empty() || !SkinnedBLASSlots[Slot].empty();
            if (SlotTLASVersion[Slot] != TLASVersion || bNeedSkinned)
            {
                TArray<FRHITLASInstanceDesc> TLASInstances;
                TLASInstances.reserve(CachedRTInstanceBindings.size() + InputsCopy.size());

                for (size_t rtIdx = 0; rtIdx < CachedRTInstanceBindings.size(); ++rtIdx)
                {
                    const auto& Bind = CachedRTInstanceBindings[rtIdx];
                    const auto& BLASVec = Bind.bMasked ? ModelMaskedBLASList : ModelBLASList;
                    if (Bind.ModelIdx < BLASVec.size() && BLASVec[Bind.ModelIdx])
                    {
                        FRHITLASInstanceDesc Desc;
                        Desc.BlasDeviceAddress = BLASVec[Bind.ModelIdx]->GetDeviceAddress();
                        Desc.CustomInstanceId = static_cast<uint32>(rtIdx);
                        Desc.Mask = (CachedVisibleFlags[Bind.SceneInstanceIdx] != 0u) ? 0xFFu : 0x00u;
                        Desc.WorldMatrix = CachedWorldMatrices[Bind.SceneInstanceIdx];
                        TLASInstances.push_back(Desc);
                    }
                }

                auto& SlotBLAS = SkinnedBLASSlots[Slot];
                TArray<FSkinnedRTInstanceGPU> SkinnedGPU;
                const uint32 SkinnedCap = static_cast<uint32>(std::min<size_t>(InputsCopy.size(), MaxSkinnedRTInstances));
                SkinnedGPU.reserve(SkinnedCap);
                if (SlotBLAS.size() < SkinnedCap)
                {
                    SlotBLAS.resize(SkinnedCap);
                }
                for (uint32 k = 0; k < SkinnedCap; ++k)
                {
                    const auto& SIn = InputsCopy[k];
                    if (!SIn.VertexBuffer || !SIn.IndexBuffer || SIn.VertexCount == 0 || SIn.TriangleCount == 0)
                    {
                        continue;
                    }
                    FRHIBLASGeometryDesc Geom;
                    Geom.VertexBuffer = SIn.VertexBuffer;
                    Geom.VertexOffsetBytes = 0;
                    Geom.VertexStride = sizeof(FSkinnedOutVertexGPU);
                    Geom.VertexCount = SIn.VertexCount;
                    Geom.IndexBuffer = SIn.IndexBuffer;
                    Geom.IndexOffsetBytes = 0;
                    Geom.TriangleCount = SIn.TriangleCount;
                    Geom.bOpaque = !SIn.bHasAlphaMasked;
                    Geom.bPreferFastBuild = true;
                    Geom.bAllowUpdate = true;

                    auto& Entry = SlotBLAS[k];
                    const bool bCanRefit = Entry.BLAS &&
                                           Entry.BoundVertexBuffer == SIn.VertexBuffer.get() &&
                                           Entry.VertexCount == SIn.VertexCount &&
                                           Entry.TriangleCount == SIn.TriangleCount &&
                                           Entry.bOpaque == Geom.bOpaque;
                    FRHIAccelerationStructureRef SkinnedBLAS = Entry.BLAS;
                    if (!bCanRefit || !RHI.UpdateBottomLevelAS(SkinnedBLAS, Geom))
                    {
                        SkinnedBLAS = RHI.BuildBottomLevelAS(Geom, "GPUScene_SkinnedBLAS_" + std::to_string(Slot) + "_" + std::to_string(k));
                        if (!SkinnedBLAS) continue;
                        Entry.BLAS = SkinnedBLAS;
                        Entry.BoundVertexBuffer = SIn.VertexBuffer.get();
                        Entry.VertexCount = SIn.VertexCount;
                        Entry.TriangleCount = SIn.TriangleCount;
                        Entry.bOpaque = Geom.bOpaque;
                    }

                    const uint32 SkinSlotIdx = static_cast<uint32>(SkinnedGPU.size());
                    FRHITLASInstanceDesc Desc;
                    Desc.BlasDeviceAddress = SkinnedBLAS->GetDeviceAddress();
                    Desc.CustomInstanceId = 0x800000u | SkinSlotIdx;
                    Desc.Mask = 0xFFu;
                    Desc.WorldMatrix = SIn.LocalToWorld;
                    TLASInstances.push_back(Desc);

                    FSkinnedRTInstanceGPU SG{};
                    SG.WorldMatrix.StoreFrom(SIn.LocalToWorld);
                    SG.VertexBufIdx = SIn.VertexBuffer->GetBindlessIndex();
                    SG.IndexBufIdx = SIn.IndexBuffer->GetBindlessIndex();
                    SG.AlbedoTexIdx = SIn.AlbedoTexIdx;
                    SG.BaseColor = { SIn.BaseColor.X, SIn.BaseColor.Y, SIn.BaseColor.Z };
                    SG.Roughness = SIn.Roughness;
                    SG.TriMatBufIdx = SIn.TriMaterialBuffer ? SIn.TriMaterialBuffer->GetBindlessIndex() : UINT32_MAX;
                    SG.MatBufIdx = SIn.MaterialBuffer ? SIn.MaterialBuffer->GetBindlessIndex() : UINT32_MAX;
                    SkinnedGPU.push_back(SG);
                }
                if (SkinnedCap == 0 && !SlotBLAS.empty())
                {
                    SlotBLAS.clear();
                }

                if (SkinnedRTInstBuffers[Slot])
                {
                    if (!SkinnedGPU.empty())
                    {
                        Cmd.UpdateBuffer(SkinnedRTInstBuffers[Slot], SkinnedGPU.data(), static_cast<uint64>(SkinnedGPU.size() * sizeof(FSkinnedRTInstanceGPU)));
                    }
                    const uint32 CurCnt = static_cast<uint32>(SkinnedGPU.size());
                    if (CurCnt < PrevSkinnedRTCount[Slot])
                    {
                        const uint64 TailOff = static_cast<uint64>(CurCnt) * sizeof(FSkinnedRTInstanceGPU);
                        const uint64 TailBytes = static_cast<uint64>(PrevSkinnedRTCount[Slot] - CurCnt) * sizeof(FSkinnedRTInstanceGPU);
                        if (TailOff + TailBytes <= SkinnedRTInstBuffers[Slot]->GetSize())
                        {
                            Cmd.FillBuffer(SkinnedRTInstBuffers[Slot], TailOff, TailBytes, 0u);
                        }
                    }
                    PrevSkinnedRTCount[Slot] = CurCnt;
                }

                if (!TLASInstances.empty())
                {
                    bool bUpdated = (TLASSlots[Slot] != nullptr) && RHI.UpdateTopLevelAS(TLASSlots[Slot], TLASInstances);
                    if (bUpdated)
                    {
                        TLAS = TLASSlots[Slot];
                        SlotTLASVersion[Slot] = TLASVersion;
                        Cmd.BindTopLevelAS(TLASSlots[Slot], Slot);
                        Cmd.FlushPendingASBuilds();
                    }
                    else
                    {
                        FRHIAccelerationStructureRef NewTLAS = RHI.BuildTopLevelAS(TLASInstances, "GPUScene_TLAS_Dynamic_" + std::to_string(Slot));
                        if (NewTLAS)
                        {
                            TLASSlots[Slot] = NewTLAS;
                            TLAS = NewTLAS;
                            SlotTLASVersion[Slot] = TLASVersion;
                            Cmd.BindTopLevelAS(NewTLAS, Slot);
                            Cmd.FlushPendingASBuilds();
                        }
                    }
                }
            }
        }
    }, /*bNeverCull=*/true);
}

uint32 FGPUScene::PumpVirtualPageStreaming(FRHICommandList* OptionalCmd, uint64 FrameIndex)
{
    if (HostPageTableEntries.empty())
    {
        return 0u;
    }

    const uint32 Slot = static_cast<uint32>(FrameIndex % GMaxFramesInFlight);
    if (bPageFaultReadbackReady[Slot] &&
        PageFaultCountReadbackBuffers[Slot] && PageFaultReadbackBuffers[Slot] &&
        PageFaultCountReadbackBuffers[Slot]->GetMappedData() && PageFaultReadbackBuffers[Slot]->GetMappedData())
    {
        const uint32 FaultCnt = std::min<uint32>(
            64u, *static_cast<const uint32*>(PageFaultCountReadbackBuffers[Slot]->GetMappedData()));
        if (FaultCnt > 0u)
        {
            const auto* Reqs = static_cast<const FNanitePageFaultRequestGPU*>(PageFaultReadbackBuffers[Slot]->GetMappedData());
            AsyncPageStreamer.EnqueueFaultRequests(Reqs, FaultCnt);
        }
        bPageFaultReadbackReady[Slot] = false;
    }

    TArray<FNaniteDecodedPageUpload> ReadyUploads;
    const uint32 Uploaded = AsyncPageStreamer.PopCompletedUploads(FNaniteAsyncPageStreamer::kStagingRingSlots, ReadyUploads);
    if (Uploaded > 0u)
    {
        uint8* MappedStaging = (PageStreamingStagingRingBuffer)
            ? static_cast<uint8*>(PageStreamingStagingRingBuffer->GetMappedData())
            : nullptr;
        const uint32 PoolPhysCap = std::max(1u, std::min<uint32>(MaxPhysicalPagesCapacity, 64u));

        for (const auto& Up : ReadyUploads)
        {
            if (Up.VirtualPageIndex >= HostPageTableEntries.size()) continue;
            auto& PTE = HostPageTableEntries[Up.VirtualPageIndex];
            uint32 PhysIdx = PTE.PhysicalPageIndex;

            if ((PTE.FlagsAndHierarchyLvl & 1u) == 0u)
            {
                if (ResidentPageCount < MaxPhysicalPagesCapacity)
                {
                    PhysIdx = ResidentPageCount++;
                }
                else
                {
                    uint32 VictimVPage = UINT32_MAX;
                    uint64 OldestTouch = UINT64_MAX;
                    for (uint32 v = 0; v < static_cast<uint32>(HostPageTableEntries.size()); ++v)
                    {
                        const uint32 Flags = HostPageTableEntries[v].FlagsAndHierarchyLvl;
                        if ((Flags & 1u) != 0u && (Flags & 2u) == 0u && v != Up.VirtualPageIndex)
                        {
                            if (HostPageLastTouchedFrame[v] < OldestTouch)
                            {
                                OldestTouch = HostPageLastTouchedFrame[v];
                                VictimVPage = v;
                            }
                        }
                    }
                    if (VictimVPage != UINT32_MAX)
                    {
                        PhysIdx = HostPageTableEntries[VictimVPage].PhysicalPageIndex;
                        HostPageTableEntries[VictimVPage].PhysicalPageIndex = 0xFFFFFFFFu;
                        HostPageTableEntries[VictimVPage].FlagsAndHierarchyLvl &= ~1u;
                    }
                    else
                    {
                        PhysIdx = Up.VirtualPageIndex % PoolPhysCap;
                    }
                }
                PTE.PhysicalPageIndex = PhysIdx;
                PTE.FlagsAndHierarchyLvl |= 1u;
            }
            HostPageLastTouchedFrame[Up.VirtualPageIndex] = FrameIndex;

            const uint32 RingSlot = (StagingRingCursor++) % FNaniteAsyncPageStreamer::kStagingRingSlots;
            const uint64 StagingOffset = static_cast<uint64>(RingSlot) * kNaniteVirtualPageSizeBytes;
            const uint64 CopyBytes = std::min<uint64>(Up.DecompressedPayload.size(), kNaniteVirtualPageSizeBytes);
            if (MappedStaging && CopyBytes > 0u)
            {
                std::memcpy(MappedStaging + StagingOffset, Up.DecompressedPayload.data(), CopyBytes);
            }
            if (OptionalCmd && PageStreamingStagingRingBuffer && PageStreamingPhysicalPoolBuffer && CopyBytes > 0u)
            {
                const uint64 DstPhysOffset = static_cast<uint64>(PhysIdx % PoolPhysCap) * kNaniteVirtualPageSizeBytes;
                OptionalCmd->CopyBuffer(PageStreamingStagingRingBuffer, StagingOffset, PageStreamingPhysicalPoolBuffer, DstPhysOffset, CopyBytes);
            }
        }

        if (OptionalCmd && ClusterPageTableBuffer)
        {
            OptionalCmd->UpdateBuffer(
                ClusterPageTableBuffer,
                HostPageTableEntries.data(),
                static_cast<uint64>(HostPageTableEntries.size()) * sizeof(FNanitePageTableEntryGPU));
        }
    }

    if (OptionalCmd && PageFaultCountBuffer && PageFaultQueueBuffer &&
        PageFaultCountReadbackBuffers[Slot] && PageFaultReadbackBuffers[Slot])
    {
        OptionalCmd->CopyBuffer(PageFaultCountBuffer, 0, PageFaultCountReadbackBuffers[Slot], 0, sizeof(uint32));
        OptionalCmd->CopyBuffer(PageFaultQueueBuffer, 0, PageFaultReadbackBuffers[Slot], 0, 64ull * sizeof(FNanitePageFaultRequestGPU));
        bPageFaultReadbackReady[Slot] = true;
    }

    return Uploaded;
}

void FGPUScene::Shutdown()
{
    AsyncPageStreamer.Stop();
    HostPageTableEntries.clear();
    HostPageLastTouchedFrame.clear();
    PageStreamingStagingRingBuffer.reset();
    PageStreamingPhysicalPoolBuffer.reset();
    for (uint32 s = 0; s < GMaxFramesInFlight; ++s)
    {
        PageFaultReadbackBuffers[s].reset();
        PageFaultCountReadbackBuffers[s].reset();
        bPageFaultReadbackReady[s] = false;
    }
    EmissiveNormalizePSO.reset();
    EmissiveGlobalScanPSO.reset();
    EmissiveBlockScanPSO.reset();
    EmissiveTransformPSO.reset();
    CachedInstanceHasEmissive.clear();
    CachedModelHasAlphaMasked.clear();
    CachedWorldMatrices.clear();
    CachedInstanceModelIndices.clear();
    CachedVisibleFlags.clear();
    CachedMovedLastFrame.clear();
    CachedInstances.clear();
    InstanceProxies.clear();
    CachedLocalCenters.clear();
    CachedLocalRadii.clear();
    for (uint32 s = 0; s < GMaxFramesInFlight; ++s)
    {
        SkinnedBLASSlots[s].clear();
        TLASSlots[s].reset();
        SkinnedRTInstBuffers[s].reset();
        InstanceOverrideBuffers[s].reset();
        DirtyOverrideIndices[s].clear();
        SlotTLASVersion[s] = 0;
    }
    CachedOverrides.clear();
    TLAS.reset();
    ActiveTLASSlot = 0;
    ActiveSkinnedRTCount = 0;
    TLASVersion = 0;
    ModelBLASList.clear();
    ModelMaskedBLASList.clear();
    CachedRTInstanceBindings.clear();
    RTInstanceInfoBuffer.reset();
    RTTriangleEmissiveIndexBuffer.reset();
    RTTriangleMaterialBuffer.reset();
    RTIndexBuffer.reset();
    EmissiveBlockSumsBuffer.reset();
    EmissiveSourceBuffer.reset();
    EmissiveTriangleBuffer.reset();
    EmissiveTriangleCount = 0;
    VoxelGridBuffer.reset();
    bHasVoxelGridData = false;
    MeshletInstanceBuffer.reset();
    MeshletBuffer.reset();
    InstanceBuffer.reset();
    ClusterLODInfoBuffer.reset();
    BVHNodeBuffer.reset();
    InstanceBVHRootBuffer.reset();
    TotalBVHNodeCount = 0;
    MaxBVHDepth = 0;
    MaterialBuffer.reset();
    VertexPoolBuffer.reset();
    IndexPoolBuffer.reset();
    ClearPageFaultsPSO.reset();
    ResolvePageFaultsPSO.reset();
    PageFaultCountBuffer.reset();
    PageFaultQueueBuffer.reset();
    MeshletVirtualPageBuffer.reset();
    ClusterPageTableBuffer.reset();
    VirtualPageCount = 0;
    ResidentPageCount = 0;
    MeshletUniqueVerticesBuffer.reset();
    MeshletLocalTrianglesBuffer.reset();
    InstanceCount = 0;
    UniqueModelCount = 0;
    UniqueMeshletCount = 0;
    MeshletInstanceCount = 0;
    GpuPersistentBytes = 0;
}
