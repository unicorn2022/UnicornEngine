#include "SkeletalSkinningPass.h"
#include "DynamicRHI.h"
#include "ShaderCompiler.h"
#include "SharedGpuTypes.h"
#include <cmath>
#include <cstring>

namespace
{
    struct FSkinnedRestVertex
    {
        float Pos[4];
        float Normal[4];
        uint32 BoneIndices[4];
        float BoneWeights[4];
    };
    static_assert(sizeof(FSkinnedRestVertex) == 64, "FSkinnedRestVertex must be 64 bytes");

    struct FSkinnedOutVertex
    {
        float Pos[3];
        float Normal[3];
        float UV[2];
    };
    static_assert(sizeof(FSkinnedOutVertex) == 32, "FSkinnedOutVertex must be 32 bytes");

    struct FComputeSkinningPC
    {
        uint32 RestVBBufIdx;
        uint32 SkinnedVBBufIdx;
        uint32 BoneBufIdx;
        uint32 VertsPerChar;
        uint32 InstanceCount;
        uint32 MaxBonesPerInstance;
        uint32 MorphDataBufIdx;
        uint32 MorphWeightBufIdx;
        uint32 MorphTargetCount;
        uint32 Pad0;
        uint32 Pad1;
        uint32 Pad2;
    };

    struct FSkeletalDrawPC
    {
        float MVP[16];
        float NormalRow0[4]; // xyz = row0, w = Metallic
        float NormalRow1[4]; // xyz = row1, w = Roughness
        float NormalRow2[4]; // xyz = row2, w = 0
        float BaseColor[4];  // rgb = color, w = 1
    };
    static_assert(sizeof(FSkeletalDrawPC) == 128, "FSkeletalDrawPC must fit in 128B push constants");

    // 6-bone humanoid rest pose (cm, Z-Up):
    // 0=Pelvis, 1=Torso, 2=Head, 3=LeftArm, 4=RightArm, 5=Legs
    const FVector GBindJointPos[6] = {
        FVector(0.0f,  0.0f,  92.0f),  // 0: Pelvis
        FVector(0.0f,  0.0f, 118.0f),  // 1: Torso
        FVector(0.0f,  0.0f, 152.0f),  // 2: Head
        FVector(0.0f, -26.0f, 138.0f), // 3: Left shoulder
        FVector(0.0f,  26.0f, 138.0f), // 4: Right shoulder
        FVector(0.0f,  0.0f,  52.0f)   // 5: Legs center
    };

    void AppendBoneBox(
        TArray<FSkinnedRestVertex>& OutV,
        TArray<uint32>& OutI,
        const FVector& Center,
        const FVector& HalfExtents,
        uint32 BoneA,
        uint32 BoneB = 0,
        float WeightA = 1.0f)
    {
        struct FFace { float N[3]; float U[3]; float V[3]; float D; };
        const FFace Faces[6] = {
            { { 1, 0, 0 }, { 0, 1, 0 }, { 0, 0, 1 }, HalfExtents.X },
            { {-1, 0, 0 }, { 0,-1, 0 }, { 0, 0, 1 }, HalfExtents.X },
            { { 0, 1, 0 }, {-1, 0, 0 }, { 0, 0, 1 }, HalfExtents.Y },
            { { 0,-1, 0 }, { 1, 0, 0 }, { 0, 0, 1 }, HalfExtents.Y },
            { { 0, 0, 1 }, { 1, 0, 0 }, { 0, 1, 0 }, HalfExtents.Z },
            { { 0, 0,-1 }, {-1, 0, 0 }, { 0, 1, 0 }, HalfExtents.Z }
        };
        const float SU[4] = { -1, 1, 1, -1 };
        const float SV[4] = { -1, -1, 1, 1 };

        for (int f = 0; f < 6; ++f)
        {
            const uint32 Base = static_cast<uint32>(OutV.size());
            const auto& F = Faces[f];
            const float HalfU = (std::abs(F.U[0]) > 0.5f) ? HalfExtents.X : ((std::abs(F.U[1]) > 0.5f) ? HalfExtents.Y : HalfExtents.Z);
            const float HalfV = (std::abs(F.V[0]) > 0.5f) ? HalfExtents.X : ((std::abs(F.V[1]) > 0.5f) ? HalfExtents.Y : HalfExtents.Z);
            for (int c = 0; c < 4; ++c)
            {
                FSkinnedRestVertex V{};
                V.Pos[0] = Center.X + F.N[0] * F.D + F.U[0] * SU[c] * HalfU + F.V[0] * SV[c] * HalfV;
                V.Pos[1] = Center.Y + F.N[1] * F.D + F.U[1] * SU[c] * HalfU + F.V[1] * SV[c] * HalfV;
                V.Pos[2] = Center.Z + F.N[2] * F.D + F.U[2] * SU[c] * HalfU + F.V[2] * SV[c] * HalfV;
                V.Pos[3] = 1.0f;
                V.Normal[0] = F.N[0];
                V.Normal[1] = F.N[1];
                V.Normal[2] = F.N[2];
                V.Normal[3] = 0.0f;
                V.BoneIndices[0] = BoneA;
                V.BoneIndices[1] = BoneB;
                V.BoneWeights[0] = WeightA;
                V.BoneWeights[1] = 1.0f - WeightA;
                OutV.push_back(V);
            }
            OutI.push_back(Base + 0); OutI.push_back(Base + 1); OutI.push_back(Base + 2);
            OutI.push_back(Base + 0); OutI.push_back(Base + 2); OutI.push_back(Base + 3);
        }
    }

    FMatrix RotY(float Deg)
    {
        return FMatrix::Rotation(FQuat::FromAxisAngle(FVector(0.0f, 1.0f, 0.0f), DegreesToRadians(Deg)));
    }

    FMatrix RotX(float Deg)
    {
        return FMatrix::Rotation(FQuat::FromAxisAngle(FVector(1.0f, 0.0f, 0.0f), DegreesToRadians(Deg)));
    }

    FMatrix RotZ(float Deg)
    {
        return FMatrix::Rotation(FQuat::FromAxisAngle(FVector(0.0f, 0.0f, 1.0f), DegreesToRadians(Deg)));
    }
}

FSkeletalSkinningPass::FSkeletalSkinningPass()
{
    Desc.TypeName = "SkeletalSkinningPass";
    Desc.StageId = "SkeletalSkinning";
    Desc.DisplayName = LOCTEXT("Pass_Skinning", "骨骼蒙皮: GPU Compute LBS");
    Desc.Category = LOCTEXT("Cat_Skinning", "骨骼蒙皮");
    Desc.BriefDescription = LOCTEXT("Pass_Skinning_Brief",
        "使用 Compute Shader 执行 4-Bone 线性混合蒙皮（LBS），支持待机呼吸、行走摆臂、挥手致意动画，并将蒙皮后几何体写入 GBuffer 完整参与延迟光照、阴影与 GI。");
    Desc.Inputs = {
        { "SkeletalMesh", LOCTEXT("Pin_SkelIn", "骨骼网格与姿态"), LOCTEXT("Pin_SkelIn_D", "Rest 顶点与当帧骨骼矩阵"), EPassPinDirection::Input, EPassResourceKind::Buffer, EPixelFormat::Unknown }
    };
    Desc.Outputs = {
        { "SkinnedVertices", LOCTEXT("Pin_SkinnedVB", "蒙皮顶点缓冲"), LOCTEXT("Pin_SkinnedVB_D", "Compute LBS 输出顶点流"), EPassPinDirection::Output, EPassResourceKind::Buffer, EPixelFormat::Unknown }
    };
    Desc.PrivateResources = {
        { "BonePalette[2]", LOCTEXT("Res_BoneBuf", "双缓冲骨骼矩阵调色板"), EPassResourceKind::Buffer, "16×8×64B ×2", 0, MaxInstances * MaxBones * 64ull * GMaxFramesInFlight, true }
    };
}

FPassMemoryFootprint FSkeletalSkinningPass::GetMemoryFootprint(const FIntPoint& /*ViewportSize*/) const
{
    FPassMemoryFootprint FP;
    FP.GpuPersistentBytes = MaxInstances * MaxBones * 64ull * GMaxFramesInFlight;
    FP.CpuPersistentBytes = 0;
    FP.GpuTransientEstBytes = 0;
    return FP;
}

bool FSkeletalSkinningPass::Initialize(FDynamicRHI& RHI)
{
    auto& SCM = FShaderCompilerManager::Get();
    const auto CSOut = SCM.CompileShader({ "/Features/SkeletalSkinning/ComputeSkinning.usf", "MainCS", EShaderFrequency::Compute });
    const auto TanOut = SCM.CompileShader({ "/Features/SkeletalSkinning/ComputeTangentRecompute.usf", "RecomputeSkinnedTangentsHalfEdgeCS", EShaderFrequency::Compute });
    if (TanOut.bSuccess)
    {
        TangentRecomputePSO = RHI.CreateComputePipelineState(
            RHI.CreateShader(EShaderFrequency::Compute, TanOut.SpirvBytes, "RecomputeSkinnedTangentsHalfEdgeCS", "Skin_HalfEdgeTangentCS"),
            "Skin_HalfEdgeTangentPSO");
    }
    const auto VSOut = SCM.CompileShader({ "/Features/SkeletalSkinning/SkeletalGBuffer.usf", "MainVS", EShaderFrequency::Vertex });
    const auto PSOut = SCM.CompileShader({ "/Features/SkeletalSkinning/SkeletalGBuffer.usf", "MainPS", EShaderFrequency::Pixel });
    if (!CSOut.bSuccess || !VSOut.bSuccess || !PSOut.bSuccess)
    {
        return false;
    }

    SkinningPSO = RHI.CreateComputePipelineState(
        RHI.CreateShader(EShaderFrequency::Compute, CSOut.SpirvBytes, "MainCS", "SkeletalSkinning_CS"), "SkeletalSkinning_PSO");

    FVertexLayoutDesc Layout;
    Layout.Stride = sizeof(FSkinnedOutVertex);
    Layout.Elements = {
        { 0, 0,  EVertexElementType::Float3 }, // Position
        { 1, 12, EVertexElementType::Float3 }, // Normal
        { 2, 24, EVertexElementType::Float2 }  // UV
    };

    FRHIGraphicsPipelineDesc PDesc;
    PDesc.VertexShader = RHI.CreateShader(EShaderFrequency::Vertex, VSOut.SpirvBytes, "MainVS", "SkeletalGBuffer_VS");
    PDesc.PixelShader  = RHI.CreateShader(EShaderFrequency::Pixel,  PSOut.SpirvBytes, "MainPS", "SkeletalGBuffer_PS");
    PDesc.VertexLayout = Layout;
    PDesc.ColorAttachmentFormats = {
        EPixelFormat::R8G8B8A8_UNORM,     // GBufferA
        EPixelFormat::R16G16B16A16_UNORM, // GBufferB
        EPixelFormat::R16G16B16A16_SFLOAT, // GBufferC
        EPixelFormat::R16G16_SFLOAT       // MotionVector
    };
    PDesc.DepthAttachmentFormat = EPixelFormat::D32_SFLOAT;
    PDesc.CullMode = ECullMode::None;
    PDesc.bFrontCounterClockwise = false;
    PDesc.bDepthTestEnable = true;
    PDesc.bDepthWriteEnable = true;
    PDesc.DepthCompareOp = ECompareOp::Greater;
    PDesc.DebugName = "SkeletalGBufferPSO";
    GBufferPSO = RHI.CreateGraphicsPipelineState(PDesc);

    LinearRepeatSampler = RHI.CreateSampler({ ESamplerFilter::Linear, ESamplerAddressMode::Repeat, 8.0f });

    for (uint32 i = 0; i < GMaxFramesInFlight; ++i)
    {
        DrawMatrixBuffers[i] = RHI.CreateBuffer({
            512ull * sizeof(FSkeletalDrawMatricesGPU), sizeof(FSkeletalDrawMatricesGPU),
            EBufferUsageFlags::StorageBuffer | EBufferUsageFlags::CpuVisible,
            FString("Skeletal_DrawMatrices_") + std::to_string(i)
        });
    }

    return SkinningPSO && GBufferPSO && LinearRepeatSampler && DrawMatrixBuffers[0];
}

void FSkeletalSkinningPass::ResetHistoryResources()
{
    LastShadowDrawItems.clear();
    LastRTInputs.clear();
    for (auto& [Key, State] : InstanceStates)
    {
        State.bHasPrevFrame = false;
        State.bPrevValidForDraw = false;
    }
}

void FSkeletalSkinningPass::Shutdown()
{
    FrameSkinnedVBHandles.clear();
    FramePrevSkinnedVBHandles.clear();
    PendingRestUploads.clear();
    InstanceStates.clear();
    AssetRestCaches.clear();
    LastShadowDrawItems.clear();
    LastRTInputs.clear();
    for (uint32 i = 0; i < GMaxFramesInFlight; ++i)
    {
        DrawMatrixBuffers[i].reset();
    }
    LinearRepeatSampler.reset();
    GBufferPSO.reset();
    TangentRecomputePSO.reset();
    SkinningPSO.reset();
}

FSkeletalSkinningPass::FAssetRestCache* FSkeletalSkinningPass::GetOrCreateRestCache(FDynamicRHI& RHI, const UStaticMesh* Mesh)
{
    if (!Mesh || !Mesh->HasSkeleton() || Mesh->RenderData.LODs.empty())
    {
        return nullptr;
    }
    auto BuildRTMaterials = [&](FAssetRestCache& Target, uint32 Sig)
    {
        const auto& SrcMats = Mesh->RenderData.Materials;
        TArray<FGPUMaterialData> GpuMats;
        if (SrcMats.empty())
        {
            GpuMats.push_back(FGPUMaterialData{});
        }
        else
        {
            GpuMats.reserve(SrcMats.size());
            for (size_t i = 0; i < SrcMats.size(); ++i)
            {
                const auto& M = SrcMats[i];
                FGPUMaterialData GM;
                GM.BaseColor[0] = M.BaseColor[0];
                GM.BaseColor[1] = M.BaseColor[1];
                GM.BaseColor[2] = M.BaseColor[2];
                uint32 MatFlags = 0u;
                if (M.bAlphaMasked)
                {
                    const uint32 CutoffU16 = static_cast<uint32>(std::clamp(M.AlphaCutoff, 0.01f, 0.99f) * 65535.0f);
                    MatFlags = 1u | (CutoffU16 << 16u);
                }
                else if (M.IsTranslucent())
                {
                    const uint32 CutoffU16 = static_cast<uint32>(0.35f * 65535.0f);
                    MatFlags = 1u | (CutoffU16 << 16u);
                }
                GM.Flags = MatFlags;
                GM.Metallic = M.Metallic;
                GM.Roughness = M.Roughness;
                GM.ShadingModelId = static_cast<float>(static_cast<uint32>(M.ShadingModel)) / 255.0f;
                uint32 AlbedoIdx = 0xFFFFu;
                uint32 MRIdx = 0xFFFFu;
                if (i < Mesh->MaterialAlbedoTextures.size() && Mesh->MaterialAlbedoTextures[i])
                    AlbedoIdx = Mesh->MaterialAlbedoTextures[i]->GetBindlessIndex() & 0xFFFFu;
                if (i < Mesh->MaterialMetallicRoughnessTextures.size() && Mesh->MaterialMetallicRoughnessTextures[i])
                    MRIdx = Mesh->MaterialMetallicRoughnessTextures[i]->GetBindlessIndex() & 0xFFFFu;
                GM.PackTexIndices = AlbedoIdx | (MRIdx << 16u);
                GM.EmissiveColor[0] = M.EmissiveColor[0];
                GM.EmissiveColor[1] = M.EmissiveColor[1];
                GM.EmissiveColor[2] = M.EmissiveColor[2];
                uint32 EmIdx = 0xFFFFu;
                uint32 NormalIdx = 0xFFFFu;
                if (i < Mesh->MaterialEmissiveTextures.size() && Mesh->MaterialEmissiveTextures[i])
                    EmIdx = Mesh->MaterialEmissiveTextures[i]->GetBindlessIndex() & 0xFFFFu;
                if (i < Mesh->MaterialNormalTextures.size() && Mesh->MaterialNormalTextures[i])
                    NormalIdx = Mesh->MaterialNormalTextures[i]->GetBindlessIndex() & 0xFFFFu;
                GM.EmissiveTexIdx = (EmIdx & 0xFFFFu) | (NormalIdx << 16u);
                GM.ClearCoat = M.ClearCoatFactor;
                GM.ClearCoatRoughness = M.ClearCoatRoughness;
                GM.NormalScale = 1.0f;
                GpuMats.push_back(GM);
            }
        }
        const uint64 MatBytes = static_cast<uint64>(GpuMats.size() * sizeof(FGPUMaterialData));
        Target.RTMaterialBuffer = RHI.CreateBuffer({
            MatBytes, sizeof(FGPUMaterialData),
            EBufferUsageFlags::StorageBuffer | EBufferUsageFlags::TransferDst,
            Mesh->Name + "_SkelRTMaterials"
        }, nullptr);
        if (Target.RTMaterialBuffer && MatBytes > 0)
        {
            FPendingRestUpload Up;
            Up.DstBuffer = Target.RTMaterialBuffer;
            Up.Bytes.resize(static_cast<size_t>(MatBytes));
            std::memcpy(Up.Bytes.data(), GpuMats.data(), static_cast<size_t>(MatBytes));
            PendingRestUploads.push_back(std::move(Up));
        }
        Target.CachedTextureBindingSignature = Sig;
    };

    auto ComputeTexSig = [&]() -> uint32
    {
        uint32 H = 2166136261u;
        auto Mix = [&](uint32 V) { H ^= V; H *= 16777619u; };
        Mix(static_cast<uint32>(Mesh->RenderData.Materials.size()));
        for (const auto& T : Mesh->MaterialAlbedoTextures) Mix(T ? (T->GetBindlessIndex() + 1u) : 0u);
        for (const auto& T : Mesh->MaterialMetallicRoughnessTextures) Mix(T ? (T->GetBindlessIndex() + 1u) : 0u);
        for (const auto& T : Mesh->MaterialNormalTextures) Mix(T ? (T->GetBindlessIndex() + 1u) : 0u);
        for (const auto& T : Mesh->MaterialEmissiveTextures) Mix(T ? (T->GetBindlessIndex() + 1u) : 0u);
        return H;
    };

    auto It = AssetRestCaches.find(Mesh);
    if (It != AssetRestCaches.end())
    {
        const uint32 Sig = ComputeTexSig();
        if (!It->second.RTMaterialBuffer || It->second.CachedTextureBindingSignature != Sig)
        {
            BuildRTMaterials(It->second, Sig);
        }
        return &It->second;
    }

    const auto& LOD0 = Mesh->RenderData.LODs[0];
    const auto& Skel = Mesh->RenderData.Skeleton;
    if (LOD0.Vertices.empty() || LOD0.Indices.empty() || Skel.VertexInfluences.size() != LOD0.Vertices.size())
    {
        return nullptr;
    }

    TArray<FSkinnedRestVertex> RestVerts(LOD0.Vertices.size());
    for (size_t i = 0; i < LOD0.Vertices.size(); ++i)
    {
        const auto& V = LOD0.Vertices[i];
        const auto& Inf = Skel.VertexInfluences[i];
        RestVerts[i].Pos[0] = V.Position[0];
        RestVerts[i].Pos[1] = V.Position[1];
        RestVerts[i].Pos[2] = V.Position[2];
        RestVerts[i].Pos[3] = V.UV[0];
        RestVerts[i].Normal[0] = V.Normal[0];
        RestVerts[i].Normal[1] = V.Normal[1];
        RestVerts[i].Normal[2] = V.Normal[2];
        RestVerts[i].Normal[3] = V.UV[1];
        for (int k = 0; k < 4; ++k)
        {
            RestVerts[i].BoneIndices[k] = Inf.BoneIndices[k];
            RestVerts[i].BoneWeights[k] = Inf.BoneWeights[k];
        }
    }

    FAssetRestCache Rest;
    Rest.VertexCount = static_cast<uint32>(LOD0.Vertices.size());
    Rest.IndexCount = static_cast<uint32>(LOD0.Indices.size());
    Rest.BoneCount = std::min<uint32>(Skel.GetBoneCount(), MaxBones);
    Rest.RestVertexBuffer = RHI.CreateBuffer({
        static_cast<uint64>(RestVerts.size() * sizeof(FSkinnedRestVertex)), sizeof(FSkinnedRestVertex),
        EBufferUsageFlags::StorageBuffer | EBufferUsageFlags::CpuVisible,
        Mesh->Name + "_SkelRestVB"
    }, RestVerts.data());
    Rest.IndexBuffer = RHI.CreateBuffer({
        static_cast<uint64>(LOD0.Indices.size() * sizeof(uint32)), sizeof(uint32),
        EBufferUsageFlags::IndexBuffer | EBufferUsageFlags::StorageBuffer |
        EBufferUsageFlags::ShaderDeviceAddress | EBufferUsageFlags::AccelerationStructureInput |
        EBufferUsageFlags::CpuVisible,
        Mesh->Name + "_SkelIB"
    }, LOD0.Indices.data());
    if (!Rest.RestVertexBuffer || !Rest.IndexBuffer)
    {
        return nullptr;
    }

    const uint32 TriCount = Rest.IndexCount / 3u;
    const uint32 MatCount = static_cast<uint32>(std::max<size_t>(1, Mesh->RenderData.Materials.size()));
    TArray<uint32> TriMats(TriCount, 0u);
    for (const auto& Sec : LOD0.Sections)
    {
        const uint32 MatIdx = (Sec.MaterialIndex < MatCount) ? Sec.MaterialIndex : 0u;
        const uint32 FirstTri = Sec.FirstIndex / 3u;
        const uint32 EndTri = std::min(TriCount, (Sec.FirstIndex + Sec.IndexCount) / 3u);
        for (uint32 t = FirstTri; t < EndTri; ++t)
        {
            TriMats[t] = MatIdx;
        }
    }
    const uint64 TriMatBytes = static_cast<uint64>(std::max<uint32>(1u, TriCount) * sizeof(uint32));
    Rest.RTTriangleMaterialBuffer = RHI.CreateBuffer({
        TriMatBytes, sizeof(uint32),
        EBufferUsageFlags::StorageBuffer | EBufferUsageFlags::TransferDst,
        Mesh->Name + "_SkelRTTriMats"
    }, nullptr);
    if (Rest.RTTriangleMaterialBuffer && !TriMats.empty())
    {
        FPendingRestUpload Up;
        Up.DstBuffer = Rest.RTTriangleMaterialBuffer;
        Up.Bytes.resize(TriMats.size() * sizeof(uint32));
        std::memcpy(Up.Bytes.data(), TriMats.data(), Up.Bytes.size());
        PendingRestUploads.push_back(std::move(Up));
    }
    BuildRTMaterials(Rest, ComputeTexSig());

    // M30-4: Pack sparse GPU MorphTarget table ([Offset, Count] per vertex + FMorphDeltaGPU array)
    if (Skel.HasMorphTargets())
    {
        Rest.MorphTargetCount = static_cast<uint32>(Skel.MorphTargets.size());
        TArray<TArray<FMorphDeltaGPU>> PerVert(Rest.VertexCount);
        for (uint32 t = 0; t < Rest.MorphTargetCount; ++t)
        {
            for (const auto& D : Skel.MorphTargets[t].SparseDeltas)
            {
                if (D.VertexIndex >= Rest.VertexCount) continue;
                FMorphDeltaGPU GD{};
                GD.TargetIndex = t;
                GD.PosDelta[0] = D.PosDelta[0]; GD.PosDelta[1] = D.PosDelta[1]; GD.PosDelta[2] = D.PosDelta[2];
                GD.NormDelta[0] = D.NormalDelta[0]; GD.NormDelta[1] = D.NormalDelta[1]; GD.NormDelta[2] = D.NormalDelta[2];
                PerVert[D.VertexIndex].push_back(GD);
            }
        }
        TArray<uint32> RangeTable(static_cast<size_t>(Rest.VertexCount) * 2u, 0u);
        TArray<FMorphDeltaGPU> FlatDeltas;
        for (uint32 v = 0; v < Rest.VertexCount; ++v)
        {
            RangeTable[static_cast<size_t>(v) * 2u]      = static_cast<uint32>(FlatDeltas.size());
            RangeTable[static_cast<size_t>(v) * 2u + 1u] = static_cast<uint32>(PerVert[v].size());
            FlatDeltas.insert(FlatDeltas.end(), PerVert[v].begin(), PerVert[v].end());
        }
        const uint64 RangeBytes = RangeTable.size() * sizeof(uint32);
        const uint64 DeltaBytes = FlatDeltas.size() * sizeof(FMorphDeltaGPU);
        const uint64 TotalMorphBytes = std::max<uint64>(16ull, RangeBytes + DeltaBytes);
        Rest.MorphDataBuffer = RHI.CreateBuffer({
            TotalMorphBytes, 4u,
            EBufferUsageFlags::StorageBuffer | EBufferUsageFlags::TransferDst,
            Mesh->Name + "_SkelMorphData"
        }, nullptr);
        if (Rest.MorphDataBuffer && (RangeBytes + DeltaBytes) > 0)
        {
            FPendingRestUpload Up;
            Up.DstBuffer = Rest.MorphDataBuffer;
            Up.Bytes.resize(static_cast<size_t>(RangeBytes + DeltaBytes));
            std::memcpy(Up.Bytes.data(), RangeTable.data(), static_cast<size_t>(RangeBytes));
            if (DeltaBytes > 0)
            {
                std::memcpy(Up.Bytes.data() + RangeBytes, FlatDeltas.data(), static_cast<size_t>(DeltaBytes));
            }
            PendingRestUploads.push_back(std::move(Up));
        }
    }

    auto [InsIt, bOk] = AssetRestCaches.emplace(Mesh, std::move(Rest));
    return bOk ? &InsIt->second : nullptr;
}

FSkeletalSkinningPass::FInstanceSkinState* FSkeletalSkinningPass::GetOrCreateInstanceState(
    FDynamicRHI& RHI, uint64 InstanceKey, const UStaticMesh* Mesh, const FAssetRestCache& Rest)
{
    auto It = InstanceStates.find(InstanceKey);
    if (It != InstanceStates.end() && It->second.SourceMesh == Mesh &&
        It->second.SkinnedVertexBuffers[0] && It->second.SkinnedVertexBuffers[1])
    {
        return &It->second;
    }

    FInstanceSkinState State;
    State.SourceMesh = Mesh;
    const FString Tag = std::to_string(InstanceKey);
    for (uint32 i = 0; i < 2; ++i)
    {
        State.SkinnedVertexBuffers[i] = RHI.CreateBuffer({
            static_cast<uint64>(Rest.VertexCount) * sizeof(FSkinnedOutVertex), sizeof(FSkinnedOutVertex),
            EBufferUsageFlags::StorageBuffer | EBufferUsageFlags::VertexBuffer |
            EBufferUsageFlags::ShaderDeviceAddress | EBufferUsageFlags::AccelerationStructureInput,
            Mesh->Name + "_Inst" + Tag + "_OutVB_" + std::to_string(i)
        });
        State.LastSkinnedAccess[i] = ERHIAccess::Unknown;
    }
    for (uint32 i = 0; i < GMaxFramesInFlight; ++i)
    {
        State.BoneBuffers[i] = RHI.CreateBuffer({
            static_cast<uint64>(MaxBones) * sizeof(FMatrix), sizeof(FMatrix),
            EBufferUsageFlags::StorageBuffer | EBufferUsageFlags::CpuVisible,
            Mesh->Name + "_Inst" + Tag + "_Bones_" + std::to_string(i)
        });
        if (Rest.MorphTargetCount > 0u)
        {
            State.MorphWeightBuffers[i] = RHI.CreateBuffer({
                static_cast<uint64>(std::max<uint32>(4u, Rest.MorphTargetCount)) * sizeof(float), sizeof(float),
                EBufferUsageFlags::StorageBuffer | EBufferUsageFlags::TransferDst,
                Mesh->Name + "_Inst" + Tag + "_MorphW_" + std::to_string(i)
            });
        }
    }
    if (!State.SkinnedVertexBuffers[0] || !State.SkinnedVertexBuffers[1])
    {
        return nullptr;
    }

    InstanceStates[InstanceKey] = std::move(State);
    return &InstanceStates[InstanceKey];
}

void FSkeletalSkinningPass::AddSkinningComputeToRDG(
    FRDGBuilder& Builder,
    const FScene& Scene,
    const FSceneView& View,
    uint64 FrameIndex)
{
    LastShadowDrawItems.clear();
    LastRTInputs.clear();
    FrameSkinnedVBHandles.clear();
    FramePrevSkinnedVBHandles.clear();
    if (!SkinningPSO || !GDynamicRHI || Scene.SkeletalMeshes.empty())
    {
        return;
    }

    const uint32 Slot = static_cast<uint32>(FrameIndex % GMaxFramesInFlight);
    const uint32 InstanceCount = static_cast<uint32>(std::min<size_t>(Scene.SkeletalMeshes.size(), MaxInstances));

    // Data-driven asset skeletal meshes (per-instance buffers + explicit RDG buffer dependencies)
    for (uint32 i = 0; i < InstanceCount; ++i)
    {
        const auto& Sk = Scene.SkeletalMeshes[i];
        if (!Sk.Mesh || !Sk.Mesh->HasSkeleton()) continue;
        FAssetRestCache* Rest = GetOrCreateRestCache(*GDynamicRHI, Sk.Mesh.get());
        if (!Rest) continue;

        const uint64 InstanceKey = (Sk.InstanceId != 0) ? Sk.InstanceId : (0x8000000000000000ull | static_cast<uint64>(i));
        FInstanceSkinState* State = GetOrCreateInstanceState(*GDynamicRHI, InstanceKey, Sk.Mesh.get(), *Rest);
        if (!State) continue;

        const uint32 CurrBufIdx = State->PingPongIdx;
        const bool bHadPrev = State->bHasPrevFrame;
        const uint32 PrevBufIdx = bHadPrev ? (1u - CurrBufIdx) : CurrBufIdx;
        const ERHIAccess PrevAccess = State->LastSkinnedAccess[CurrBufIdx];

        State->ActiveCurrBufIdx = CurrBufIdx;
        State->ActivePrevBufIdx = PrevBufIdx;
        State->bPrevValidForDraw = bHadPrev;
        State->PingPongIdx = 1u - CurrBufIdx;
        State->bHasPrevFrame = true;
        State->LastSkinnedAccess[CurrBufIdx] = ERHIAccess::VertexBuffer;

        if (bHadPrev && State->SkinnedVertexBuffers[PrevBufIdx])
        {
            FRDGBufferHandle PrevVBHandle = Builder.RegisterExternalBuffer(
                "SkinnedPrevVB_Inst_" + std::to_string(i),
                State->SkinnedVertexBuffers[PrevBufIdx],
                State->LastSkinnedAccess[PrevBufIdx]);
            Builder.QueueBufferExtraction(PrevVBHandle, ERHIAccess::SRVGraphics);
            FramePrevSkinnedVBHandles[InstanceKey] = PrevVBHandle;
            State->LastSkinnedAccess[PrevBufIdx] = ERHIAccess::SRVGraphics;
        }

        TArray<FMatrix> SkinMats;
        if (Sk.PoseEval.bUseExplicitPose)
        {
            Sk.Mesh->RenderData.Skeleton.EvaluateBlendedPose(
                Sk.PoseEval.ClipA, Sk.PoseEval.TimeA, Sk.PoseEval.bLoopA,
                Sk.PoseEval.ClipB, Sk.PoseEval.TimeB, Sk.PoseEval.bLoopB,
                Sk.PoseEval.BlendAlpha, SkinMats);
        }
        else
        {
            Sk.Mesh->RenderData.Skeleton.EvaluatePose(Sk.ClipIndex, View.TimeSeconds * Sk.AnimSpeed, SkinMats);
        }
        if (SkinMats.size() > MaxBones) SkinMats.resize(MaxBones);

        FRHIBufferRef ActiveBoneBuf = State->BoneBuffers[Slot];
        FRHIBufferRef RestVB = Rest->RestVertexBuffer;
        FRHIBufferRef OutVB = State->SkinnedVertexBuffers[CurrBufIdx];
        FRHIBufferRef MorphDataBuf = Rest->MorphDataBuffer;
        FRHIBufferRef ActiveMorphWeightBuf = State->MorphWeightBuffers[Slot];
        TArray<float> MorphWeights;
        if (Rest->MorphTargetCount > 0u && MorphDataBuf && ActiveMorphWeightBuf)
        {
            Sk.Mesh->RenderData.Skeleton.EvaluateMorphWeights(View.TimeSeconds * Sk.AnimSpeed, MorphWeights, true);
        }
        const uint32 VertCount = Rest->VertexCount;
        const uint32 BoneCount = static_cast<uint32>(SkinMats.size());
        const uint32 MorphTargetCount = Rest->MorphTargetCount;

        FSkinnedShadowDrawItem ShadowItem;
        ShadowItem.VertexBuffer = OutVB;
        ShadowItem.IndexBuffer  = Rest->IndexBuffer;
        ShadowItem.IndexCount   = Rest->IndexCount;
        ShadowItem.FirstIndex   = 0u;
        ShadowItem.VertexBufferOffset = 0u;
        ShadowItem.LocalToWorld = Sk.LocalToWorld;
        for (size_t mi = 0; mi < Sk.Mesh->RenderData.Materials.size(); ++mi)
        {
            const auto& Mat = Sk.Mesh->RenderData.Materials[mi];
            if (Mat.bAlphaMasked || Mat.IsTranslucent())
            {
                ShadowItem.bAlphaMasked = true;
                ShadowItem.AlphaCutoff  = Mat.bAlphaMasked ? Mat.AlphaCutoff : 0.35f;
                if (mi < Sk.Mesh->MaterialAlbedoTextures.size() && Sk.Mesh->MaterialAlbedoTextures[mi])
                {
                    ShadowItem.AlbedoTexIdx = Sk.Mesh->MaterialAlbedoTextures[mi]->GetBindlessIndex();
                }
                break;
            }
        }
        LastShadowDrawItems.push_back(std::move(ShadowItem));

        FRDGBufferHandle OutVBHandle = Builder.RegisterExternalBuffer(
            "SkinnedVB_Inst_" + std::to_string(i), OutVB, PrevAccess);
        Builder.QueueBufferExtraction(OutVBHandle, ERHIAccess::VertexBuffer);
        FrameSkinnedVBHandles[InstanceKey] = OutVBHandle;

        FSkinnedRTInstanceInput RTIn;
        RTIn.VertexBuffer = OutVB;
        RTIn.IndexBuffer = Rest->IndexBuffer;
        RTIn.TriMaterialBuffer = Rest->RTTriangleMaterialBuffer;
        RTIn.MaterialBuffer = Rest->RTMaterialBuffer;
        RTIn.VertexBufferHandle = OutVBHandle;
        RTIn.VertexCount = Rest->VertexCount;
        RTIn.TriangleCount = Rest->IndexCount / 3u;
        RTIn.LocalToWorld = Sk.LocalToWorld;
        if (!Sk.Mesh->MaterialAlbedoTextures.empty() && Sk.Mesh->MaterialAlbedoTextures[0])
        {
            RTIn.AlbedoTexIdx = Sk.Mesh->MaterialAlbedoTextures[0]->GetBindlessIndex();
        }
        if (!Sk.Mesh->RenderData.Materials.empty())
        {
            const auto& M0 = Sk.Mesh->RenderData.Materials[0];
            RTIn.BaseColor = FVector(M0.BaseColor[0], M0.BaseColor[1], M0.BaseColor[2]);
            RTIn.Roughness = M0.Roughness;
            for (const auto& Mat : Sk.Mesh->RenderData.Materials)
            {
                if (Mat.bAlphaMasked || Mat.IsTranslucent()) { RTIn.bHasAlphaMasked = true; break; }
            }
        }
        LastRTInputs.push_back(std::move(RTIn));

        TArray<FRDGBufferUsage> SkinWrites = { { OutVBHandle, ERHIAccess::UAVCompute } };
        FRDGBufferHandle MorphWeightHandle;
        if (!MorphWeights.empty() && ActiveMorphWeightBuf)
        {
            MorphWeightHandle = Builder.RegisterExternalBuffer(
                "SkelMorphWeights_Inst_" + std::to_string(i), ActiveMorphWeightBuf, ERHIAccess::Unknown);
            Builder.QueueBufferExtraction(MorphWeightHandle, ERHIAccess::SRVCompute);
            SkinWrites.push_back({ MorphWeightHandle, ERHIAccess::CopyDst });
        }

        Builder.AddPass("Skeletal_AssetSkinning_" + std::to_string(i),
            {}, {},
            {}, SkinWrites,
            [this, ActiveBoneBuf, RestVB, OutVB, MorphDataBuf, ActiveMorphWeightBuf, MorphWeights = std::move(MorphWeights), SkinMats = std::move(SkinMats), VertCount, BoneCount, MorphTargetCount](FRDGPassExecuteContext& Ctx)
        {
            if (!ActiveBoneBuf || !RestVB || !OutVB || BoneCount == 0u) return;
            auto& Cmd = Ctx.RHICmdList;
            Cmd.UpdateBuffer(ActiveBoneBuf, SkinMats.data(), static_cast<uint64>(SkinMats.size() * sizeof(FMatrix)));
            if (!MorphWeights.empty() && ActiveMorphWeightBuf)
            {
                Cmd.UpdateBuffer(ActiveMorphWeightBuf, MorphWeights.data(), static_cast<uint64>(MorphWeights.size() * sizeof(float)));
            }
            Cmd.SetComputePipeline(SkinningPSO);
            FComputeSkinningPC PC{};
            PC.RestVBBufIdx        = RestVB->GetBindlessIndex();
            PC.SkinnedVBBufIdx     = OutVB->GetBindlessIndex();
            PC.BoneBufIdx          = ActiveBoneBuf->GetBindlessIndex();
            PC.VertsPerChar        = VertCount;
            PC.InstanceCount       = 1u;
            PC.MaxBonesPerInstance = MaxBones;
            PC.MorphDataBufIdx     = (MorphDataBuf && ActiveMorphWeightBuf && !MorphWeights.empty()) ? MorphDataBuf->GetBindlessIndex() : UINT32_MAX;
            PC.MorphWeightBufIdx   = (MorphDataBuf && ActiveMorphWeightBuf && !MorphWeights.empty()) ? ActiveMorphWeightBuf->GetBindlessIndex() : UINT32_MAX;
            PC.MorphTargetCount    = MorphTargetCount;
            Cmd.SetPushConstants(&PC, sizeof(PC));
            Cmd.Dispatch((VertCount + 63u) / 64u, 1u, 1u);
        }, /*bNeverCull=*/false);
    }

    // M27-3: Flush deferred skeletal RT material/tri-mat uploads on the GPU command buffer (zero ImmediateSubmit)
    if (!PendingRestUploads.empty())
    {
        TArray<FPendingRestUpload> Uploads = std::move(PendingRestUploads);
        PendingRestUploads.clear();
        TArray<FRDGBufferUsage> BufWrites;
        BufWrites.reserve(Uploads.size());
        for (size_t u = 0; u < Uploads.size(); ++u)
        {
            if (Uploads[u].DstBuffer)
            {
                FRDGBufferHandle H = Builder.RegisterExternalBuffer(
                    "SkelRestUpload_" + std::to_string(u), Uploads[u].DstBuffer, ERHIAccess::Unknown);
                Builder.QueueBufferExtraction(H, ERHIAccess::SRVCompute);
                BufWrites.push_back({ H, ERHIAccess::CopyDst });
            }
        }
        Builder.AddPass("Skeletal_RestUpload", {}, {}, {}, BufWrites,
            [Uploads = std::move(Uploads)](FRDGPassExecuteContext& Ctx)
        {
            for (const auto& Up : Uploads)
            {
                if (Up.DstBuffer && !Up.Bytes.empty())
                {
                    Ctx.RHICmdList.UpdateBuffer(Up.DstBuffer, Up.Bytes.data(), static_cast<uint64>(Up.Bytes.size()));
                }
            }
        }, /*bNeverCull=*/true);
    }
}

void FSkeletalSkinningPass::AddGBufferDrawToRDG(
    FRDGBuilder& Builder,
    const FGBufferTargets& GBuffer,
    const FScene& Scene,
    const FSceneView& View,
    uint64 FrameIndex)
{
    if (!GBufferPSO || Scene.SkeletalMeshes.empty())
    {
        return;
    }

    const uint32 W = static_cast<uint32>(std::max(1, View.ViewportSize.X));
    const uint32 H = static_cast<uint32>(std::max(1, View.ViewportSize.Y));
    const uint32 InstanceCount = static_cast<uint32>(std::min<size_t>(Scene.SkeletalMeshes.size(), MaxInstances));
    const TArray<FSkeletalMeshData> Instances = Scene.SkeletalMeshes;
    const uint32 Slot = static_cast<uint32>(FrameIndex % GMaxFramesInFlight);
    FRHIBufferRef ActiveMatBuf = DrawMatrixBuffers[Slot];

    const uint32 SampIdx = LinearRepeatSampler ? LinearRepeatSampler->GetBindlessIndex() : 0u;
    TArray<FSkeletalDrawMatricesGPU> DrawMats;
    DrawMats.reserve(512);
    TArray<uint32> InstanceDrawBase(InstanceCount, 0u);
    for (uint32 i = 0; i < InstanceCount; ++i)
    {
        InstanceDrawBase[i] = static_cast<uint32>(DrawMats.size());
        const auto& Sk = Instances[i];
        const FMatrix CurrUnjit = View.ViewProjMatrixUnjittered * Sk.LocalToWorld;
        const FMatrix PrevUnjit = View.PrevViewProjMatrixUnjittered * Sk.PrevLocalToWorld;
        const uint64 InstanceKey = (Sk.InstanceId != 0) ? Sk.InstanceId : (0x8000000000000000ull | static_cast<uint64>(i));
        uint32 PrevVBBufIdx = 0u;
        uint32 bHasPrevSkinned = 0u;
        if (auto SIt = InstanceStates.find(InstanceKey); SIt != InstanceStates.end())
        {
            const auto& State = SIt->second;
            if (State.bPrevValidForDraw && State.SkinnedVertexBuffers[State.ActivePrevBufIdx])
            {
                PrevVBBufIdx = State.SkinnedVertexBuffers[State.ActivePrevBufIdx]->GetBindlessIndex();
                bHasPrevSkinned = 1u;
            }
        }
        if (Sk.Mesh && Sk.Mesh->HasSkeleton() && !Sk.Mesh->RenderData.LODs.empty() && !Sk.Mesh->RenderData.LODs[0].Sections.empty())
        {
            const auto& Secs = Sk.Mesh->RenderData.LODs[0].Sections;
            const auto& Mats = Sk.Mesh->RenderData.Materials;
            for (const auto& Sec : Secs)
            {
                if (DrawMats.size() >= 512) break;
                FSkeletalDrawMatricesGPU DM{};
                DM.CurrMVPUnjit.StoreFrom(CurrUnjit);
                DM.PrevMVPUnjit.StoreFrom(PrevUnjit);
                uint32 AlbedoIdx = 0xFFFFu;
                uint32 MRIdx = 0xFFFFu;
                uint32 NormalIdx = 0xFFFFu;
                uint32 Flags = 0u;
                if (Sec.MaterialIndex < Sk.Mesh->MaterialAlbedoTextures.size() && Sk.Mesh->MaterialAlbedoTextures[Sec.MaterialIndex])
                {
                    AlbedoIdx = Sk.Mesh->MaterialAlbedoTextures[Sec.MaterialIndex]->GetBindlessIndex();
                }
                if (Sec.MaterialIndex < Sk.Mesh->MaterialMetallicRoughnessTextures.size() && Sk.Mesh->MaterialMetallicRoughnessTextures[Sec.MaterialIndex])
                {
                    MRIdx = Sk.Mesh->MaterialMetallicRoughnessTextures[Sec.MaterialIndex]->GetBindlessIndex();
                }
                if (Sec.MaterialIndex < Sk.Mesh->MaterialNormalTextures.size() && Sk.Mesh->MaterialNormalTextures[Sec.MaterialIndex])
                {
                    NormalIdx = Sk.Mesh->MaterialNormalTextures[Sec.MaterialIndex]->GetBindlessIndex();
                }
                if (Sec.MaterialIndex < Mats.size())
                {
                    if (Mats[Sec.MaterialIndex].bAlphaMasked)
                    {
                        const uint32 CutoffU16 = static_cast<uint32>(std::clamp(Mats[Sec.MaterialIndex].AlphaCutoff, 0.01f, 0.99f) * 65535.0f);
                        Flags = 1u | (CutoffU16 << 16u);
                    }
                    else if (Mats[Sec.MaterialIndex].IsTranslucent())
                    {
                        const uint32 CutoffU16 = static_cast<uint32>(0.35f * 65535.0f);
                        Flags = 1u | (CutoffU16 << 16u);
                    }
                }
                DM.TexParams[0] = AlbedoIdx;
                DM.TexParams[1] = MRIdx;
                DM.TexParams[2] = SampIdx;
                DM.TexParams[3] = Flags;
                DM.ExtraParams[0] = PrevVBBufIdx;
                DM.ExtraParams[1] = NormalIdx;
                DM.ExtraParams[2] = 0xFFFFu;
                DM.ExtraParams[3] = bHasPrevSkinned;
                DrawMats.push_back(DM);
            }
        }
        else if (DrawMats.size() < 512)
        {
            FSkeletalDrawMatricesGPU DM{};
            DM.CurrMVPUnjit.StoreFrom(CurrUnjit);
            DM.PrevMVPUnjit.StoreFrom(PrevUnjit);
            DM.TexParams[0] = 0xFFFFu;
            DM.TexParams[1] = 0xFFFFu;
            DM.TexParams[2] = SampIdx;
            DM.TexParams[3] = 0u;
            DM.ExtraParams[0] = PrevVBBufIdx;
            DM.ExtraParams[1] = 0xFFFFu;
            DM.ExtraParams[2] = 0xFFFFu;
            DM.ExtraParams[3] = bHasPrevSkinned;
            DrawMats.push_back(DM);
        }
    }

    TArray<FRDGTextureUsage> Writes = {
        { GBuffer.GBufferA,     ERHIAccess::RTV },
        { GBuffer.GBufferB,     ERHIAccess::RTV },
        { GBuffer.GBufferC,     ERHIAccess::RTV },
        { GBuffer.MotionVector, ERHIAccess::RTV },
        { GBuffer.SceneDepth,   ERHIAccess::DSVWrite }
    };

    TArray<FRDGBufferUsage> BufReads;
    for (const auto& [Key, Handle] : FrameSkinnedVBHandles)
    {
        if (Handle.IsValid())
        {
            BufReads.push_back({ Handle, ERHIAccess::VertexBuffer });
        }
    }
    for (const auto& [Key, Handle] : FramePrevSkinnedVBHandles)
    {
        if (Handle.IsValid())
        {
            BufReads.push_back({ Handle, ERHIAccess::SRVGraphics });
        }
    }

    Builder.AddPass("Skeletal_GBufferDraw", {}, Writes, BufReads, {},
        [this, GBuffer, Instances, InstanceCount, ActiveMatBuf, DrawMats = std::move(DrawMats), InstanceDrawBase = std::move(InstanceDrawBase), View, W, H](FRDGPassExecuteContext& Ctx)
    {
        if (!GBufferPSO) return;
        auto& Cmd = Ctx.RHICmdList;

        if (ActiveMatBuf && !DrawMats.empty())
        {
            Cmd.UpdateBuffer(ActiveMatBuf, DrawMats.data(), DrawMats.size() * sizeof(FSkeletalDrawMatricesGPU));
        }

        FRHIRenderingInfo Info;
        Info.RenderArea = { static_cast<int32>(W), static_cast<int32>(H) };
        Info.ColorAttachments = {
            { Ctx.GetTexture(GBuffer.GBufferA),     ELoadOp::Load, EStoreOp::Store, FLinearColor(0, 0, 0, 0) },
            { Ctx.GetTexture(GBuffer.GBufferB),     ELoadOp::Load, EStoreOp::Store, FLinearColor(0.5f, 0.5f, 0.5f, 0.5f) },
            { Ctx.GetTexture(GBuffer.GBufferC),     ELoadOp::Load, EStoreOp::Store, FLinearColor(0, 0, 0, 1) },
            { Ctx.GetTexture(GBuffer.MotionVector), ELoadOp::Load, EStoreOp::Store, FLinearColor(0, 0, 0, 0) }
        };
        Info.DepthAttachment = { Ctx.GetTexture(GBuffer.SceneDepth), ELoadOp::Load, EStoreOp::Store, 0.0f };

        Cmd.BeginRendering(Info);
        Cmd.SetViewport(0.0f, 0.0f, static_cast<float>(W), static_cast<float>(H));
        Cmd.SetScissor(0, 0, W, H);
        Cmd.SetGraphicsPipeline(GBufferPSO);

        const uint32 DrawBufIdx = ActiveMatBuf ? ActiveMatBuf->GetBindlessIndex() : 0u;
        for (uint32 i = 0; i < InstanceCount; ++i)
        {
            const auto& Sk = Instances[i];
            if (Sk.Mesh && Sk.Mesh->HasSkeleton())
            {
                auto RIt = AssetRestCaches.find(Sk.Mesh.get());
                if (RIt == AssetRestCaches.end()) continue;
                const uint64 InstanceKey = (Sk.InstanceId != 0) ? Sk.InstanceId : (0x8000000000000000ull | static_cast<uint64>(i));
                auto SIt = InstanceStates.find(InstanceKey);
                if (SIt == InstanceStates.end()) continue;
                const auto& State = SIt->second;
                Cmd.BindVertexBuffer(State.SkinnedVertexBuffers[State.ActiveCurrBufIdx], 0);
                Cmd.BindIndexBuffer(RIt->second.IndexBuffer, 0, true);

                const FMatrix MVP = View.ViewProjMatrix * Sk.LocalToWorld;
                const auto& LOD0 = Sk.Mesh->RenderData.LODs[0];
                const auto& Mats = Sk.Mesh->RenderData.Materials;
                uint32 DrawIdxCursor = InstanceDrawBase[i];
                for (const auto& Sec : LOD0.Sections)
                {
                    if (Sec.IndexCount == 0 || DrawIdxCursor >= DrawMats.size()) continue;
                    const FMaterialAssetData M = (Sec.MaterialIndex < Mats.size()) ? Mats[Sec.MaterialIndex] : FMaterialAssetData{};
                    FSkeletalDrawPC PC{};
                    std::memcpy(PC.MVP, MVP.Data(), sizeof(PC.MVP));
                    // Exact cofactor/adjugate rows for LocalToWorld 3x3 normal transform (handles non-uniform scale & mirroring)
                    const FVector C0(Sk.LocalToWorld.M[0][0], Sk.LocalToWorld.M[0][1], Sk.LocalToWorld.M[0][2]);
                    const FVector C1(Sk.LocalToWorld.M[1][0], Sk.LocalToWorld.M[1][1], Sk.LocalToWorld.M[1][2]);
                    const FVector C2(Sk.LocalToWorld.M[2][0], Sk.LocalToWorld.M[2][1], Sk.LocalToWorld.M[2][2]);
                    const FVector Cof0 = FVector::CrossProduct(C1, C2);
                    const FVector Cof1 = FVector::CrossProduct(C2, C0);
                    const FVector Cof2 = FVector::CrossProduct(C0, C1);
                    const float Det = FVector::DotProduct(C0, Cof0);
                    const float Sign = (Det < 0.0f) ? -1.0f : 1.0f;
                    PC.NormalRow0[0] = Cof0.X * Sign; PC.NormalRow0[1] = Cof1.X * Sign; PC.NormalRow0[2] = Cof2.X * Sign; PC.NormalRow0[3] = M.Metallic;
                    PC.NormalRow1[0] = Cof0.Y * Sign; PC.NormalRow1[1] = Cof1.Y * Sign; PC.NormalRow1[2] = Cof2.Y * Sign; PC.NormalRow1[3] = M.Roughness;
                    PC.NormalRow2[0] = Cof0.Z * Sign; PC.NormalRow2[1] = Cof1.Z * Sign; PC.NormalRow2[2] = Cof2.Z * Sign;
                    const uint32 PackedDraw = (DrawBufIdx << 16u) | (DrawIdxCursor & 0xFFFFu);
                    std::memcpy(&PC.NormalRow2[3], &PackedDraw, sizeof(uint32));
                    PC.BaseColor[0] = M.BaseColor[0]; PC.BaseColor[1] = M.BaseColor[1]; PC.BaseColor[2] = M.BaseColor[2]; PC.BaseColor[3] = 1.0f;
                    Cmd.SetPushConstants(&PC, sizeof(PC));
                    Cmd.DrawIndexed(Sec.IndexCount, 1u, Sec.FirstIndex, 0, 0u);
                    ++DrawIdxCursor;
                }
            }
        }
        Cmd.EndRendering();
    });
}
