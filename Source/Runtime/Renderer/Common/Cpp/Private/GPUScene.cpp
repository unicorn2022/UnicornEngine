#include "GPUScene.h"
#include "DynamicRHI.h"
#include "AssetImporter.h"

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
        uint32 VertexCount = 0;
        uint32 MeshletOffset = 0;
        uint32 MeshletCount = 0;
        uint32 MaterialBase = 0;
        uint32 RTFirstTriangle = 0;
        uint32 RTTriangleCount = 0;
        uint32 ModelIndex = 0;
    };
}

void FGPUScene::UploadFromScene(FDynamicRHI& RHI, const FScene& Scene)
{
    Shutdown();

    TArray<FStaticMeshVertex> Vertices;
    TArray<uint32> Indices;
    TArray<FGPUMeshlet> Meshlets;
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
            Range.RTFirstTriangle = static_cast<uint32>(RTOpaqueIndices.size() / 3u);
            Range.ModelIndex = static_cast<uint32>(UniqueModelRanges.size());

            // 1. Append model vertices and flattened meshlet draw indices
            Vertices.insert(Vertices.end(), LOD0.Vertices.begin(), LOD0.Vertices.end());
            Indices.insert(Indices.end(), LOD0.MeshletDrawIndices.begin(), LOD0.MeshletDrawIndices.end());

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

                // Collect opaque triangles for hardware RayQuery BLAS & material lookup
                for (uint32 t = 0; t < ML.TriangleCount; ++t)
                {
                    const uint32 BaseIdx = ML.FirstDrawIndex + t * 3u;
                    if (BaseIdx + 2u < LOD0.MeshletDrawIndices.size())
                    {
                        RTOpaqueIndices.push_back(LOD0.MeshletDrawIndices[BaseIdx + 0u]);
                        RTOpaqueIndices.push_back(LOD0.MeshletDrawIndices[BaseIdx + 1u]);
                        RTOpaqueIndices.push_back(LOD0.MeshletDrawIndices[BaseIdx + 2u]);
                        RTTriangleMaterials.push_back(GML.MaterialIndex);
                    }
                }
            }
            Range.MeshletCount = static_cast<uint32>(Meshlets.size()) - Range.MeshletOffset;
            Range.RTTriangleCount = static_cast<uint32>(RTOpaqueIndices.size() / 3u) - Range.RTFirstTriangle;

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
        Inst.MaterialBase = Range.MaterialBase;
        Instances.push_back(Inst);
        RTInstanceInfos.emplace_back(Range.BaseVertex, Range.RTFirstTriangle, Range.RTTriangleCount, Range.MaterialBase);
        InstanceModelIndices.push_back(Range.ModelIndex);
        InstanceWorldMatrices.push_back(Proxy->LocalToWorld);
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
          EBufferUsageFlags::VertexBuffer | EBufferUsageFlags::StorageBuffer |
          EBufferUsageFlags::ShaderDeviceAddress | EBufferUsageFlags::AccelerationStructureInput,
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
            for (size_t m = 0; m < UniqueModelRanges.size(); ++m)
            {
                const auto& R = UniqueModelRanges[m];
                if (R.RTTriangleCount == 0 || R.VertexCount == 0) continue;
                FRHIBLASGeometryDesc Geom;
                Geom.VertexBuffer = VertexPoolBuffer;
                Geom.VertexOffsetBytes = static_cast<uint64>(R.BaseVertex) * sizeof(FStaticMeshVertex);
                Geom.VertexStride = sizeof(FStaticMeshVertex);
                Geom.VertexCount = R.VertexCount;
                Geom.IndexBuffer = RTIndexBuffer;
                Geom.IndexOffsetBytes = static_cast<uint64>(R.RTFirstTriangle) * 3ull * sizeof(uint32);
                Geom.TriangleCount = R.RTTriangleCount;
                ModelBLASList[m] = RHI.BuildBottomLevelAS(Geom, "GPUScene_BLAS_" + std::to_string(m));
            }

            TArray<FRHITLASInstanceDesc> TLASInstances;
            TLASInstances.reserve(Instances.size());
            for (size_t i = 0; i < Instances.size(); ++i)
            {
                const uint32 ModelIdx = InstanceModelIndices[i];
                if (ModelIdx < ModelBLASList.size() && ModelBLASList[ModelIdx])
                {
                    FRHITLASInstanceDesc Desc;
                    Desc.BlasDeviceAddress = ModelBLASList[ModelIdx]->GetDeviceAddress();
                    Desc.CustomInstanceId = static_cast<uint32>(i);
                    Desc.Mask = 0xFFu;
                    Desc.WorldMatrix = InstanceWorldMatrices[i];
                    TLASInstances.push_back(Desc);
                }
            }
            if (!TLASInstances.empty())
            {
                TLAS = RHI.BuildTopLevelAS(TLASInstances, "GPUScene_TLAS");
                if (TLAS)
                {
                    RHI.BindTopLevelAS(TLAS);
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
            const FMatrix& WMat = InstanceWorldMatrices[i];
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
            const FMatrix& WMat = InstanceWorldMatrices[i];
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
            }
        }
        if (EmissiveTris.size() > MaxEmissiveTriangles)
        {
            std::partial_sort(
                EmissiveTris.begin(),
                EmissiveTris.begin() + MaxEmissiveTriangles,
                EmissiveTris.end(),
                [](const FGPUEmissiveTriangle& A, const FGPUEmissiveTriangle& B) { return A.Power > B.Power; });
            EmissiveTris.resize(MaxEmissiveTriangles);
        }
        float TotalEmPower = 0.0f;
        for (auto& E : EmissiveTris)
        {
            TotalEmPower += E.Power;
            E.CumulativeCDF = TotalEmPower;
        }
        EmissiveTriangleBuffer.reset();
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
            if (EmissiveTriangleBuffer)
            {
                EmissiveTriangleCount = static_cast<uint32>(EmissiveTris.size());
                GpuPersistentBytes += EmBytes;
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
    TLAS.reset();
    ModelBLASList.clear();
    RTInstanceInfoBuffer.reset();
    RTTriangleMaterialBuffer.reset();
    RTIndexBuffer.reset();
    EmissiveTriangleBuffer.reset();
    EmissiveTriangleCount = 0;
    VoxelGridBuffer.reset();
    bHasVoxelGridData = false;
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
