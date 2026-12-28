#include "SkeletalSkinningPass.h"
#include "DynamicRHI.h"
#include "ShaderCompiler.h"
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
        uint32 Pad[2];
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
    const uint64 SkinnedBytes = static_cast<uint64>(VertsPerChar) * MaxInstances * sizeof(FSkinnedOutVertex);
    FP.GpuPersistentBytes = SkinnedBytes + MaxInstances * MaxBones * 64ull * GMaxFramesInFlight;
    FP.CpuPersistentBytes = 0;
    FP.GpuTransientEstBytes = 0;
    return FP;
}

bool FSkeletalSkinningPass::BuildProceduralCharacter(FDynamicRHI& RHI)
{
    for (uint32 i = 0; i < 8; ++i)
    {
        InvBindPose[i] = FMatrix::Identity();
    }
    for (uint32 i = 0; i < 6; ++i)
    {
        InvBindPose[i] = FMatrix::Translation(GBindJointPos[i]).Inverted();
    }

    TArray<FSkinnedRestVertex> Verts;
    TArray<uint32> Indices;

    // 0: Pelvis block
    AppendBoneBox(Verts, Indices, FVector(0.0f, 0.0f, 92.0f), FVector(12.0f, 18.0f, 12.0f), 0);
    // 1: Torso chest
    AppendBoneBox(Verts, Indices, FVector(0.0f, 0.0f, 122.0f), FVector(14.0f, 22.0f, 22.0f), 1, 0, 0.85f);
    // 2: Head + visor
    AppendBoneBox(Verts, Indices, FVector(0.0f, 0.0f, 160.0f), FVector(13.0f, 13.0f, 14.0f), 2, 1, 0.90f);
    // 3: Left arm
    AppendBoneBox(Verts, Indices, FVector(0.0f, -31.0f, 118.0f), FVector(7.0f, 7.0f, 26.0f), 3, 1, 0.92f);
    // 4: Right arm
    AppendBoneBox(Verts, Indices, FVector(0.0f,  31.0f, 118.0f), FVector(7.0f, 7.0f, 26.0f), 4, 1, 0.92f);
    // 5: Left & Right legs
    AppendBoneBox(Verts, Indices, FVector(0.0f, -10.0f, 44.0f), FVector(8.5f, 8.5f, 44.0f), 5, 0, 0.92f);
    AppendBoneBox(Verts, Indices, FVector(0.0f,  10.0f, 44.0f), FVector(8.5f, 8.5f, 44.0f), 5, 0, 0.92f);

    VertsPerChar = static_cast<uint32>(Verts.size());
    IndicesPerChar = static_cast<uint32>(Indices.size());

    RestVertexBuffer = RHI.CreateBuffer({
        static_cast<uint64>(Verts.size() * sizeof(FSkinnedRestVertex)), sizeof(FSkinnedRestVertex),
        EBufferUsageFlags::StorageBuffer | EBufferUsageFlags::CpuVisible,
        "Skeletal_RestVB"
    });
    SkinnedVertexBuffer = RHI.CreateBuffer({
        static_cast<uint64>(VertsPerChar) * MaxInstances * sizeof(FSkinnedOutVertex), sizeof(FSkinnedOutVertex),
        EBufferUsageFlags::StorageBuffer | EBufferUsageFlags::VertexBuffer,
        "Skeletal_SkinnedVB"
    });
    IndexBuffer = RHI.CreateBuffer({
        static_cast<uint64>(Indices.size() * sizeof(uint32)), sizeof(uint32),
        EBufferUsageFlags::IndexBuffer | EBufferUsageFlags::CpuVisible,
        "Skeletal_IB"
    });
    if (!RestVertexBuffer || !SkinnedVertexBuffer || !IndexBuffer) return false;
    RestVertexBuffer->UpdateData(Verts.data(), static_cast<uint64>(Verts.size() * sizeof(FSkinnedRestVertex)));
    IndexBuffer->UpdateData(Indices.data(), static_cast<uint64>(Indices.size() * sizeof(uint32)));
    return true;
}

bool FSkeletalSkinningPass::Initialize(FDynamicRHI& RHI)
{
    auto& SCM = FShaderCompilerManager::Get();
    const auto CSOut = SCM.CompileShader({ "/Features/SkeletalSkinning/ComputeSkinning.usf", "MainCS", EShaderFrequency::Compute });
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
    PDesc.CullMode = ECullMode::Back;
    PDesc.bFrontCounterClockwise = true;
    PDesc.bDepthTestEnable = true;
    PDesc.bDepthWriteEnable = true;
    PDesc.DepthCompareOp = ECompareOp::GreaterOrEqual;
    PDesc.DebugName = "SkeletalGBufferPSO";
    GBufferPSO = RHI.CreateGraphicsPipelineState(PDesc);

    struct FSkeletalDrawMatricesGPU
    {
        float CurrMVPUnjit[16];
        float PrevMVPUnjit[16];
        uint32 TexParams[4]; // x=AlbedoTexIdx, y=MRTexIdx, z=SamplerIdx, w=Flags
    };
    static_assert(sizeof(FSkeletalDrawMatricesGPU) == 144, "FSkeletalDrawMatricesGPU must be 144 bytes");

    LinearRepeatSampler = RHI.CreateSampler({ ESamplerFilter::Linear, ESamplerAddressMode::Repeat, 8.0f });

    for (uint32 i = 0; i < GMaxFramesInFlight; ++i)
    {
        BoneBuffers[i] = RHI.CreateBuffer({
            MaxInstances * 8ull * 64ull, 64,
            EBufferUsageFlags::StorageBuffer | EBufferUsageFlags::CpuVisible,
            FString("Skeletal_Bones_") + std::to_string(i)
        });
        DrawMatrixBuffers[i] = RHI.CreateBuffer({
            64ull * sizeof(FSkeletalDrawMatricesGPU), sizeof(FSkeletalDrawMatricesGPU),
            EBufferUsageFlags::StorageBuffer | EBufferUsageFlags::CpuVisible,
            FString("Skeletal_DrawMatrices_") + std::to_string(i)
        });
    }

    bSkinnedBufInitialized = false;
    return SkinningPSO && GBufferPSO && LinearRepeatSampler && BuildProceduralCharacter(RHI) && BoneBuffers[0] && DrawMatrixBuffers[0];
}

void FSkeletalSkinningPass::Shutdown()
{
    AssetCaches.clear();
    LastShadowDrawItems.clear();
    for (uint32 i = 0; i < GMaxFramesInFlight; ++i)
    {
        DrawMatrixBuffers[i].reset();
        BoneBuffers[i].reset();
    }
    IndexBuffer.reset();
    SkinnedVertexBuffer.reset();
    RestVertexBuffer.reset();
    LinearRepeatSampler.reset();
    GBufferPSO.reset();
    SkinningPSO.reset();
    bSkinnedBufInitialized = false;
}

FSkeletalSkinningPass::FAssetSkinCache* FSkeletalSkinningPass::GetOrCreateAssetCache(FDynamicRHI& RHI, const UStaticMesh* Mesh)
{
    if (!Mesh || !Mesh->HasSkeleton() || Mesh->RenderData.LODs.empty())
    {
        return nullptr;
    }
    auto It = AssetCaches.find(Mesh);
    if (It != AssetCaches.end())
    {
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

    FAssetSkinCache Cache;
    Cache.VertexCount = static_cast<uint32>(LOD0.Vertices.size());
    Cache.IndexCount = static_cast<uint32>(LOD0.Indices.size());
    Cache.BoneCount = std::min<uint32>(Skel.GetBoneCount(), MaxBones);
    Cache.RestVertexBuffer = RHI.CreateBuffer({
        static_cast<uint64>(RestVerts.size() * sizeof(FSkinnedRestVertex)), sizeof(FSkinnedRestVertex),
        EBufferUsageFlags::StorageBuffer | EBufferUsageFlags::CpuVisible,
        Mesh->Name + "_SkelRestVB"
    }, RestVerts.data());
    for (uint32 i = 0; i < 2; ++i)
    {
        Cache.SkinnedVertexBuffers[i] = RHI.CreateBuffer({
            static_cast<uint64>(Cache.VertexCount) * sizeof(FSkinnedOutVertex), sizeof(FSkinnedOutVertex),
            EBufferUsageFlags::StorageBuffer | EBufferUsageFlags::VertexBuffer,
            Mesh->Name + "_SkelOutVB_" + std::to_string(i)
        });
    }
    Cache.IndexBuffer = RHI.CreateBuffer({
        static_cast<uint64>(LOD0.Indices.size() * sizeof(uint32)), sizeof(uint32),
        EBufferUsageFlags::IndexBuffer | EBufferUsageFlags::CpuVisible,
        Mesh->Name + "_SkelIB"
    }, LOD0.Indices.data());
    for (uint32 i = 0; i < GMaxFramesInFlight; ++i)
    {
        Cache.BoneBuffers[i] = RHI.CreateBuffer({
            static_cast<uint64>(MaxBones) * sizeof(FMatrix), sizeof(FMatrix),
            EBufferUsageFlags::StorageBuffer | EBufferUsageFlags::CpuVisible,
            Mesh->Name + "_SkelBones_" + std::to_string(i)
        });
    }
    if (!Cache.RestVertexBuffer || !Cache.SkinnedVertexBuffers[0] || !Cache.SkinnedVertexBuffers[1] || !Cache.IndexBuffer)
    {
        return nullptr;
    }

    auto [InsIt, bOk] = AssetCaches.emplace(Mesh, std::move(Cache));
    return bOk ? &InsIt->second : nullptr;
}

void FSkeletalSkinningPass::AddSkinningComputeToRDG(
    FRDGBuilder& Builder,
    const FScene& Scene,
    const FSceneView& View,
    uint64 FrameIndex)
{
    LastShadowDrawItems.clear();
    if (!SkinningPSO || !GDynamicRHI || Scene.SkeletalMeshes.empty())
    {
        return;
    }

    const uint32 Slot = static_cast<uint32>(FrameIndex % GMaxFramesInFlight);

    // 1. Data-driven asset skeletal meshes (Assimp bones + keyframe animations, up to 128 bones)
    for (const auto& Sk : Scene.SkeletalMeshes)
    {
        if (!Sk.Mesh || !Sk.Mesh->HasSkeleton()) continue;
        FAssetSkinCache* Cache = GetOrCreateAssetCache(*GDynamicRHI, Sk.Mesh.get());
        if (!Cache) continue;

        const uint32 CurrBufIdx = Cache->PingPongIdx;
        const bool bFirst = !Cache->bHasPrevFrame;
        Cache->PingPongIdx = 1u - Cache->PingPongIdx;
        Cache->bHasPrevFrame = true;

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

        FRHIBufferRef ActiveBoneBuf = Cache->BoneBuffers[Slot];
        FRHIBufferRef RestVB = Cache->RestVertexBuffer;
        FRHIBufferRef OutVB = Cache->SkinnedVertexBuffers[CurrBufIdx];
        const uint32 VertCount = Cache->VertexCount;
        const uint32 BoneCount = static_cast<uint32>(SkinMats.size());

        LastShadowDrawItems.push_back({ OutVB, Cache->IndexBuffer, Cache->IndexCount, 0u, 0u, Sk.LocalToWorld });

        Builder.AddPass("Skeletal_AssetSkinning", {}, {},
            [this, ActiveBoneBuf, RestVB, OutVB, SkinMats = std::move(SkinMats), VertCount, BoneCount, bFirst](FRDGPassExecuteContext& Ctx)
        {
            if (!ActiveBoneBuf || !RestVB || !OutVB || BoneCount == 0u) return;
            auto& Cmd = Ctx.RHICmdList;
            Cmd.UpdateBuffer(ActiveBoneBuf, SkinMats.data(), static_cast<uint64>(SkinMats.size() * sizeof(FMatrix)));
            Cmd.TransitionBuffer(OutVB, bFirst ? ERHIAccess::Unknown : ERHIAccess::VertexBuffer, ERHIAccess::UAVCompute);
            Cmd.SetComputePipeline(SkinningPSO);
            FComputeSkinningPC PC{};
            PC.RestVBBufIdx        = RestVB->GetBindlessIndex();
            PC.SkinnedVBBufIdx     = OutVB->GetBindlessIndex();
            PC.BoneBufIdx          = ActiveBoneBuf->GetBindlessIndex();
            PC.VertsPerChar        = VertCount;
            PC.InstanceCount       = 1u;
            PC.MaxBonesPerInstance = MaxBones;
            Cmd.SetPushConstants(&PC, sizeof(PC));
            Cmd.Dispatch((VertCount + 63u) / 64u, 1u, 1u);
            Cmd.TransitionBuffer(OutVB, ERHIAccess::UAVCompute, ERHIAccess::VertexBuffer);
        }, /*bNeverCull=*/true);
    }

    // 2. Procedural fallback characters (for scenes without an imported skeletal mesh asset)
    TArray<FSkeletalMeshData> ProcMeshes;
    for (const auto& Sk : Scene.SkeletalMeshes)
    {
        if (!Sk.Mesh || !Sk.Mesh->HasSkeleton())
        {
            ProcMeshes.push_back(Sk);
        }
    }
    if (ProcMeshes.empty() || !SkinnedVertexBuffer)
    {
        return;
    }

    const uint32 InstanceCount = static_cast<uint32>(std::min<size_t>(ProcMeshes.size(), MaxInstances));
    FRHIBufferRef ActiveBoneBuf = BoneBuffers[Slot];
    const bool bFirstInit = !bSkinnedBufInitialized;
    bSkinnedBufInitialized = true;

    TArray<FMatrix> PackedBones(InstanceCount * 8u, FMatrix::Identity());
    for (uint32 i = 0; i < InstanceCount; ++i)
    {
        const auto& Sk = ProcMeshes[i];
        const float T = Sk.PoseEval.bUseExplicitPose ? Sk.PoseEval.TimeA : (View.TimeSeconds * Sk.AnimSpeed);
        const ESkeletalAnimClip ActiveClip = Sk.PoseEval.bUseExplicitPose
            ? static_cast<ESkeletalAnimClip>(Sk.PoseEval.ClipA % 3u)
            : Sk.AnimClip;

        float PelvisBob = 0.0f;
        float TorsoYaw = 0.0f, TorsoPitch = 0.0f;
        float HeadYaw = 0.0f, HeadPitch = 0.0f;
        float LArmPitch = 0.0f, RArmPitch = 0.0f, RArmRoll = 0.0f;
        float LegPitch = 0.0f;

        if (ActiveClip == ESkeletalAnimClip::IdleBreathing)
        {
            PelvisBob = std::sin(T * 2.2f) * 2.5f;
            TorsoPitch = std::sin(T * 2.2f) * 2.5f;
            HeadYaw = std::sin(T * 1.1f) * 14.0f;
            LArmPitch = std::sin(T * 2.2f) * 5.0f;
            RArmPitch = -std::sin(T * 2.2f) * 5.0f;
        }
        else if (ActiveClip == ESkeletalAnimClip::WalkCycle)
        {
            PelvisBob = std::abs(std::sin(T * 4.5f)) * 4.0f;
            TorsoYaw = std::sin(T * 4.5f) * 8.0f;
            LArmPitch = std::sin(T * 4.5f) * 32.0f;
            RArmPitch = -std::sin(T * 4.5f) * 32.0f;
            LegPitch = std::sin(T * 4.5f) * 14.0f;
        }
        else // WaveGreeting
        {
            PelvisBob = std::sin(T * 2.4f) * 2.0f;
            TorsoYaw = std::sin(T * 1.6f) * 10.0f;
            HeadPitch = std::sin(T * 2.4f) * 6.0f;
            HeadYaw = std::sin(T * 1.3f) * 12.0f;
            LArmPitch = std::sin(T * 2.0f) * 8.0f;
            RArmPitch = -140.0f;
            RArmRoll = 28.0f + std::sin(T * 6.5f) * 24.0f;
        }

        const FMatrix M0 = FMatrix::Translation(GBindJointPos[0] + FVector(0.0f, 0.0f, PelvisBob));
        const FMatrix M1 = M0 * FMatrix::Translation(GBindJointPos[1] - GBindJointPos[0]) * RotZ(TorsoYaw) * RotY(TorsoPitch);
        const FMatrix M2 = M1 * FMatrix::Translation(GBindJointPos[2] - GBindJointPos[1]) * RotZ(HeadYaw) * RotY(HeadPitch);
        const FMatrix M3 = M1 * FMatrix::Translation(GBindJointPos[3] - GBindJointPos[1]) * RotY(LArmPitch);
        const FMatrix M4 = M1 * FMatrix::Translation(GBindJointPos[4] - GBindJointPos[1]) * RotY(RArmPitch) * RotX(RArmRoll);
        const FMatrix M5 = M0 * FMatrix::Translation(GBindJointPos[5] - GBindJointPos[0]) * RotY(LegPitch);

        const uint32 Base = i * 8u;
        PackedBones[Base + 0] = M0 * InvBindPose[0];
        PackedBones[Base + 1] = M1 * InvBindPose[1];
        PackedBones[Base + 2] = M2 * InvBindPose[2];
        PackedBones[Base + 3] = M3 * InvBindPose[3];
        PackedBones[Base + 4] = M4 * InvBindPose[4];
        PackedBones[Base + 5] = M5 * InvBindPose[5];

        LastShadowDrawItems.push_back({
            SkinnedVertexBuffer, IndexBuffer, IndicesPerChar, 0u,
            static_cast<uint64>(i) * VertsPerChar * sizeof(FSkinnedOutVertex),
            Sk.LocalToWorld
        });
    }

    const uint32 TotalVerts = VertsPerChar * InstanceCount;
    Builder.AddPass("Skeletal_ComputeSkinning", {}, {},
        [this, ActiveBoneBuf, PackedBones, InstanceCount, TotalVerts, bFirstInit](FRDGPassExecuteContext& Ctx)
    {
        if (!ActiveBoneBuf || !RestVertexBuffer || !SkinnedVertexBuffer) return;
        auto& Cmd = Ctx.RHICmdList;
        Cmd.UpdateBuffer(ActiveBoneBuf, PackedBones.data(), static_cast<uint64>(PackedBones.size() * sizeof(FMatrix)));
        Cmd.TransitionBuffer(SkinnedVertexBuffer, bFirstInit ? ERHIAccess::Unknown : ERHIAccess::VertexBuffer, ERHIAccess::UAVCompute);
        Cmd.SetComputePipeline(SkinningPSO);

        FComputeSkinningPC PC{};
        PC.RestVBBufIdx        = RestVertexBuffer->GetBindlessIndex();
        PC.SkinnedVBBufIdx     = SkinnedVertexBuffer->GetBindlessIndex();
        PC.BoneBufIdx          = ActiveBoneBuf->GetBindlessIndex();
        PC.VertsPerChar        = VertsPerChar;
        PC.InstanceCount       = InstanceCount;
        PC.MaxBonesPerInstance = 8u;
        Cmd.SetPushConstants(&PC, sizeof(PC));
        Cmd.Dispatch((TotalVerts + 63u) / 64u, 1u, 1u);
        Cmd.TransitionBuffer(SkinnedVertexBuffer, ERHIAccess::UAVCompute, ERHIAccess::VertexBuffer);
    }, /*bNeverCull=*/true);
}

void FSkeletalSkinningPass::AddGBufferDrawToRDG(
    FRDGBuilder& Builder,
    const FGBufferTargets& GBuffer,
    const FScene& Scene,
    const FSceneView& View,
    uint64 FrameIndex)
{
    if (!GBufferPSO || !SkinnedVertexBuffer || !IndexBuffer || Scene.SkeletalMeshes.empty())
    {
        return;
    }

    const uint32 W = static_cast<uint32>(std::max(1, View.ViewportSize.X));
    const uint32 H = static_cast<uint32>(std::max(1, View.ViewportSize.Y));
    const uint32 InstanceCount = static_cast<uint32>(std::min<size_t>(Scene.SkeletalMeshes.size(), MaxInstances));
    const TArray<FSkeletalMeshData> Instances = Scene.SkeletalMeshes;
    const uint32 Slot = static_cast<uint32>(FrameIndex % GMaxFramesInFlight);
    FRHIBufferRef ActiveMatBuf = DrawMatrixBuffers[Slot];

    struct FSkeletalDrawMatricesGPU
    {
        float CurrMVPUnjit[16];
        float PrevMVPUnjit[16];
        uint32 TexParams[4];
    };
    const uint32 SampIdx = LinearRepeatSampler ? LinearRepeatSampler->GetBindlessIndex() : 0u;
    TArray<FSkeletalDrawMatricesGPU> DrawMats;
    DrawMats.reserve(64);
    TArray<uint32> InstanceDrawBase(InstanceCount, 0u);
    for (uint32 i = 0; i < InstanceCount; ++i)
    {
        InstanceDrawBase[i] = static_cast<uint32>(DrawMats.size());
        const auto& Sk = Instances[i];
        const FMatrix CurrUnjit = View.ViewProjMatrixUnjittered * Sk.LocalToWorld;
        const FMatrix PrevUnjit = View.PrevViewProjMatrixUnjittered * Sk.PrevLocalToWorld;
        if (Sk.Mesh && Sk.Mesh->HasSkeleton() && !Sk.Mesh->RenderData.LODs.empty() && !Sk.Mesh->RenderData.LODs[0].Sections.empty())
        {
            const auto& Secs = Sk.Mesh->RenderData.LODs[0].Sections;
            for (const auto& Sec : Secs)
            {
                if (DrawMats.size() >= 64) break;
                FSkeletalDrawMatricesGPU DM{};
                std::memcpy(DM.CurrMVPUnjit, CurrUnjit.Data(), 64);
                std::memcpy(DM.PrevMVPUnjit, PrevUnjit.Data(), 64);
                uint32 AlbedoIdx = 0xFFFFu;
                uint32 MRIdx = 0xFFFFu;
                if (Sec.MaterialIndex < Sk.Mesh->MaterialAlbedoTextures.size() && Sk.Mesh->MaterialAlbedoTextures[Sec.MaterialIndex])
                {
                    AlbedoIdx = Sk.Mesh->MaterialAlbedoTextures[Sec.MaterialIndex]->GetBindlessIndex();
                }
                if (Sec.MaterialIndex < Sk.Mesh->MaterialMetallicRoughnessTextures.size() && Sk.Mesh->MaterialMetallicRoughnessTextures[Sec.MaterialIndex])
                {
                    MRIdx = Sk.Mesh->MaterialMetallicRoughnessTextures[Sec.MaterialIndex]->GetBindlessIndex();
                }
                DM.TexParams[0] = AlbedoIdx;
                DM.TexParams[1] = MRIdx;
                DM.TexParams[2] = SampIdx;
                DM.TexParams[3] = 0u;
                DrawMats.push_back(DM);
            }
        }
        else if (DrawMats.size() < 64)
        {
            FSkeletalDrawMatricesGPU DM{};
            std::memcpy(DM.CurrMVPUnjit, CurrUnjit.Data(), 64);
            std::memcpy(DM.PrevMVPUnjit, PrevUnjit.Data(), 64);
            DM.TexParams[0] = 0xFFFFu;
            DM.TexParams[1] = 0xFFFFu;
            DM.TexParams[2] = SampIdx;
            DM.TexParams[3] = 0u;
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

    Builder.AddPass("Skeletal_GBufferDraw", {}, Writes,
        [this, GBuffer, Instances, InstanceCount, ActiveMatBuf, DrawMats = std::move(DrawMats), InstanceDrawBase = std::move(InstanceDrawBase), View, W, H](FRDGPassExecuteContext& Ctx)
    {
        if (!GBufferPSO || !SkinnedVertexBuffer || !IndexBuffer) return;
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
        Cmd.BindIndexBuffer(IndexBuffer, 0, true);

        const uint32 DrawBufIdx = ActiveMatBuf ? ActiveMatBuf->GetBindlessIndex() : 0u;
        uint32 ProcDrawIdx = 0u;
        for (uint32 i = 0; i < InstanceCount; ++i)
        {
            const auto& Sk = Instances[i];
            if (Sk.Mesh && Sk.Mesh->HasSkeleton())
            {
                auto CIt = AssetCaches.find(Sk.Mesh.get());
                if (CIt == AssetCaches.end()) continue;
                const auto& Cache = CIt->second;
                const uint32 CurrBufIdx = 1u - Cache.PingPongIdx;
                Cmd.BindVertexBuffer(Cache.SkinnedVertexBuffers[CurrBufIdx], 0);
                Cmd.BindIndexBuffer(Cache.IndexBuffer, 0, true);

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
                    PC.NormalRow0[0] = Sk.LocalToWorld.M[0][0]; PC.NormalRow0[1] = Sk.LocalToWorld.M[1][0]; PC.NormalRow0[2] = Sk.LocalToWorld.M[2][0]; PC.NormalRow0[3] = M.Metallic;
                    PC.NormalRow1[0] = Sk.LocalToWorld.M[0][1]; PC.NormalRow1[1] = Sk.LocalToWorld.M[1][1]; PC.NormalRow1[2] = Sk.LocalToWorld.M[2][1]; PC.NormalRow1[3] = M.Roughness;
                    PC.NormalRow2[0] = Sk.LocalToWorld.M[0][2]; PC.NormalRow2[1] = Sk.LocalToWorld.M[1][2]; PC.NormalRow2[2] = Sk.LocalToWorld.M[2][2];
                    const uint32 PackedDraw = (DrawBufIdx << 16u) | (DrawIdxCursor & 0xFFFFu);
                    std::memcpy(&PC.NormalRow2[3], &PackedDraw, sizeof(uint32));
                    PC.BaseColor[0] = M.BaseColor[0]; PC.BaseColor[1] = M.BaseColor[1]; PC.BaseColor[2] = M.BaseColor[2]; PC.BaseColor[3] = 1.0f;
                    Cmd.SetPushConstants(&PC, sizeof(PC));
                    Cmd.DrawIndexed(Sec.IndexCount, 1u, Sec.FirstIndex, 0, 0u);
                    ++DrawIdxCursor;
                }
                continue;
            }

            const uint64 VBOffset = static_cast<uint64>(ProcDrawIdx++) * VertsPerChar * sizeof(FSkinnedOutVertex);
            Cmd.BindVertexBuffer(SkinnedVertexBuffer, VBOffset);
            Cmd.BindIndexBuffer(IndexBuffer, 0, true);

            const FMatrix MVP = View.ViewProjMatrix * Sk.LocalToWorld;
            FSkeletalDrawPC PC{};
            std::memcpy(PC.MVP, MVP.Data(), sizeof(PC.MVP));
            PC.NormalRow0[0] = Sk.LocalToWorld.M[0][0]; PC.NormalRow0[1] = Sk.LocalToWorld.M[1][0]; PC.NormalRow0[2] = Sk.LocalToWorld.M[2][0]; PC.NormalRow0[3] = Sk.Metallic;
            PC.NormalRow1[0] = Sk.LocalToWorld.M[0][1]; PC.NormalRow1[1] = Sk.LocalToWorld.M[1][1]; PC.NormalRow1[2] = Sk.LocalToWorld.M[2][1]; PC.NormalRow1[3] = Sk.Roughness;
            PC.NormalRow2[0] = Sk.LocalToWorld.M[0][2]; PC.NormalRow2[1] = Sk.LocalToWorld.M[1][2]; PC.NormalRow2[2] = Sk.LocalToWorld.M[2][2];
            const uint32 PackedDraw = (DrawBufIdx << 16u) | (InstanceDrawBase[i] & 0xFFFFu);
            std::memcpy(&PC.NormalRow2[3], &PackedDraw, sizeof(uint32));
            PC.BaseColor[0]  = Sk.BaseColor.X; PC.BaseColor[1] = Sk.BaseColor.Y; PC.BaseColor[2] = Sk.BaseColor.Z; PC.BaseColor[3] = 1.0f;
            Cmd.SetPushConstants(&PC, sizeof(PC));
            Cmd.DrawIndexed(IndicesPerChar, 1u, 0u, 0, 0u);
        }
        Cmd.EndRendering();
    });
}
