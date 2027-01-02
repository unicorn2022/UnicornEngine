#include "VegetationPass.h"
#include "DynamicRHI.h"
#include "ShaderCompiler.h"
#include "SharedGpuTypes.h"
#include "UE59ExtendedGpuTypes.h"
#include <cmath>
#include <cstring>

namespace
{
    struct FFoliageVertex
    {
        float Pos[3];
        float Normal[3];
        float UV[2]; // UV.y = 0 at root -> 1 at tip for wind sway & color gradient
    };
    static_assert(sizeof(FFoliageVertex) == 32, "FFoliageVertex must be 32 bytes");

    struct FVegetationPC
    {
        float MVP[16];
        float BaseColorAndTime[4];  // rgb = base color, w = TimeSeconds
        float TipColorAndWindS[4];  // rgb = tip color, w = WindStrength (cm)
        float WindParams[4];        // x = WindSpeed, y = Roughness, z = InstancePhase, w = packed (DrawBufIdx << 16) | ClusterIdx
        uint32 ExtraWind[4];        // x = WindSpringBufIdx, y = SpringCount, z = asuint(AlphaCutoff), w = asuint(InstancePhase)
    };
    static_assert(sizeof(FVegetationPC) == 128, "FVegetationPC must fit in 128B push constants");
}

bool FVegetationPass::Initialize(FDynamicRHI& RHI)
{
    auto& SCM = FShaderCompilerManager::Get();
    const auto VSOut = SCM.CompileShader({ "/Features/Vegetation/VegetationGBuffer.usf", "MainVS", EShaderFrequency::Vertex });
    const auto PSOut = SCM.CompileShader({ "/Features/Vegetation/VegetationGBuffer.usf", "MainPS", EShaderFrequency::Pixel });
    if (!VSOut.bSuccess || !PSOut.bSuccess)
    {
        return false;
    }

    FVertexLayoutDesc Layout;
    Layout.Stride = sizeof(FFoliageVertex);
    Layout.Elements = {
        { 0, 0,  EVertexElementType::Float3 }, // Position
        { 1, 12, EVertexElementType::Float3 }, // Normal
        { 2, 24, EVertexElementType::Float2 }  // UV (y = root-to-tip wind weight)
    };

    FRHIGraphicsPipelineDesc PDesc;
    PDesc.ColorAttachmentFormats = {
        EPixelFormat::R8G8B8A8_UNORM,     // GBufferA
        EPixelFormat::R16G16B16A16_UNORM, // GBufferB
        EPixelFormat::R16G16B16A16_SFLOAT, // GBufferC
        EPixelFormat::R16G16_SFLOAT       // MotionVector
    };
    PDesc.DepthAttachmentFormat = EPixelFormat::D32_SFLOAT;
    PDesc.CullMode = ECullMode::None; // Two-sided foliage blades
    PDesc.bDepthTestEnable = true;
    PDesc.bDepthWriteEnable = true;
    PDesc.DepthCompareOp = ECompareOp::GreaterOrEqual;
    PDesc.DebugName = "VegetationGBufferPSO";

    LinearRepeatSampler = RHI.CreateSampler({ ESamplerFilter::Linear, ESamplerAddressMode::Repeat, 8.0f });

    // Data-driven foliage GPU Instancing permutation (matches 48B FStaticMeshVertex)
    FShaderPermutationKey FolPerm;
    FolPerm.SetBool("FOLIAGE_ASSET", true);
    const auto AVSOut = SCM.CompilePermutation({ "/Features/Vegetation/VegetationGBuffer.usf", "MainVS", EShaderFrequency::Vertex }, FolPerm);
    const auto APSOut = SCM.CompilePermutation({ "/Features/Vegetation/VegetationGBuffer.usf", "MainPS", EShaderFrequency::Pixel }, FolPerm);
    if (AVSOut.bSuccess && APSOut.bSuccess)
    {
        FVertexLayoutDesc AssetLayout;
        AssetLayout.Stride = sizeof(FStaticMeshVertex);
        AssetLayout.Elements = {
            { 0, offsetof(FStaticMeshVertex, Position), EVertexElementType::Float3 },
            { 1, offsetof(FStaticMeshVertex, Normal),   EVertexElementType::Float3 },
            { 2, offsetof(FStaticMeshVertex, UV),       EVertexElementType::Float2 }
        };
        FRHIGraphicsPipelineDesc APDesc = PDesc;
        APDesc.VertexShader = RHI.CreateShader(EShaderFrequency::Vertex, AVSOut.SpirvBytes, "MainVS", "VegetationAsset_VS");
        APDesc.PixelShader  = RHI.CreateShader(EShaderFrequency::Pixel,  APSOut.SpirvBytes, "MainPS", "VegetationAsset_PS");
        APDesc.VertexLayout = AssetLayout;
        APDesc.DebugName = "VegetationAssetInstancedPSO";
        AssetInstancedPSO = RHI.CreateGraphicsPipelineState(APDesc);
    }

    for (uint32 i = 0; i < GMaxFramesInFlight; ++i)
    {
        DrawMatrixBuffers[i] = RHI.CreateBuffer({
            MaxClusters * sizeof(FVegetationDrawMatricesGPU), sizeof(FVegetationDrawMatricesGPU),
            EBufferUsageFlags::StorageBuffer | EBufferUsageFlags::CpuVisible,
            FString("Vegetation_DrawMatrices_") + std::to_string(i)
        });
    }

    return AssetInstancedPSO && LinearRepeatSampler && DrawMatrixBuffers[0];
}

void FVegetationPass::Shutdown()
{
    for (uint32 i = 0; i < GMaxFramesInFlight; ++i)
    {
        DrawMatrixBuffers[i].reset();
    }
    LinearRepeatSampler.reset();
    AssetInstancedPSO.reset();
}

void FVegetationPass::AddToRDG(
    FRDGBuilder& Builder,
    const FGBufferTargets& GBuffer,
    const FScene& Scene,
    const FSceneView& View,
    uint64 FrameIndex,
    FRDGBufferHandle WindSpringBuf)
{
    // Collect asset foliage instances from Scene.VegetationClusters (with Mesh) and Scene.Primitives (bIsFoliage)
    TMap<const UStaticMesh*, TArray<FVegetationClusterData>> AssetBatches;
    TArray<FVegetationClusterData> ProcClusters;
    for (const auto& V : Scene.VegetationClusters)
    {
        if (V.Mesh && V.Mesh->VertexBuffer && V.Mesh->IndexBuffer && !V.Mesh->RenderData.LODs.empty())
        {
            AssetBatches[V.Mesh.get()].push_back(V);
        }
        else
        {
            ProcClusters.push_back(V);
        }
    }
    for (const auto& P : Scene.Primitives)
    {
        if (P && P->bVisible && P->bIsFoliage && P->Mesh && P->Mesh->VertexBuffer && P->Mesh->IndexBuffer && !P->Mesh->RenderData.LODs.empty())
        {
            FVegetationClusterData V;
            V.LocalToWorld = P->LocalToWorld;
            V.PrevLocalToWorld = P->PrevLocalToWorld;
            V.WindStrength = P->FoliageWindStrength;
            V.WindSpeed = P->FoliageWindSpeed;
            V.Mesh = P->Mesh;
            AssetBatches[P->Mesh.get()].push_back(V);
        }
    }

    if (!AssetInstancedPSO || AssetBatches.empty())
    {
        return;
    }

    const uint32 W = static_cast<uint32>(std::max(1, View.ViewportSize.X));
    const uint32 H = static_cast<uint32>(std::max(1, View.ViewportSize.Y));
    const uint32 Slot = static_cast<uint32>(FrameIndex % GMaxFramesInFlight);
    FRHIBufferRef ActiveMatBuf = DrawMatrixBuffers[Slot];

    TArray<FVegetationDrawMatricesGPU> DrawMats;
    DrawMats.reserve(MaxClusters);

    struct FAssetBatchRecord
    {
        TSharedPtr<UStaticMesh> Mesh;
        uint32 BaseInstance = 0;
        uint32 InstanceCount = 0;
        float LocalMinZ = 0.0f;
        float LocalMaxZ = 100.0f;
        float WindStrength = 14.0f;
        float WindSpeed = 1.8f;
    };
    TArray<FAssetBatchRecord> AssetBatchList;
    for (const auto& [MeshPtr, Insts] : AssetBatches)
    {
        if (Insts.empty() || DrawMats.size() >= MaxClusters) break;
        const uint32 BaseInst = static_cast<uint32>(DrawMats.size());
        const uint32 BatchCount = static_cast<uint32>(std::min<size_t>(Insts.size(), MaxClusters - DrawMats.size()));
        for (uint32 k = 0; k < BatchCount; ++k)
        {
            const FMatrix& L2W = Insts[k].LocalToWorld;
            const FMatrix CurrUnjit = View.ViewProjMatrixUnjittered * L2W;
            const FMatrix PrevUnjit = View.PrevViewProjMatrixUnjittered * Insts[k].PrevLocalToWorld;
            FVegetationDrawMatricesGPU M{};
            M.CurrMVPUnjit.StoreFrom(CurrUnjit);
            M.PrevMVPUnjit.StoreFrom(PrevUnjit);
            M.PrevTime = View.PrevTimeSeconds;
            M.Pad[0] = View.JitterOffset.X;
            M.Pad[1] = View.JitterOffset.Y;
            M.Pad[2] = 0.0f;
            const FVector C0(L2W.M[0][0], L2W.M[0][1], L2W.M[0][2]);
            const FVector C1(L2W.M[1][0], L2W.M[1][1], L2W.M[1][2]);
            const FVector C2(L2W.M[2][0], L2W.M[2][1], L2W.M[2][2]);
            const FVector Cof0 = FVector::CrossProduct(C1, C2);
            const FVector Cof1 = FVector::CrossProduct(C2, C0);
            const FVector Cof2 = FVector::CrossProduct(C0, C1);
            const float Det = FVector::DotProduct(C0, Cof0);
            const float Sign = (Det < 0.0f) ? -1.0f : 1.0f;
            M.NormalRow0 = { Cof0.X * Sign, Cof1.X * Sign, Cof2.X * Sign, 0.0f };
            M.NormalRow1 = { Cof0.Y * Sign, Cof1.Y * Sign, Cof2.Y * Sign, 0.0f };
            M.NormalRow2 = { Cof0.Z * Sign, Cof1.Z * Sign, Cof2.Z * Sign, 0.0f };
            DrawMats.push_back(M);
        }
        const auto& B = MeshPtr->RenderData.LocalBounds;
        AssetBatchList.push_back({
            Insts[0].Mesh, BaseInst, BatchCount,
            B.bIsValid ? B.Min.Z : 0.0f,
            B.bIsValid ? B.Max.Z : 100.0f,
            Insts[0].WindStrength,
            Insts[0].WindSpeed
        });
    }

    TArray<FRDGTextureUsage> Writes = {
        { GBuffer.GBufferA,     ERHIAccess::RTV },
        { GBuffer.GBufferB,     ERHIAccess::RTV },
        { GBuffer.GBufferC,     ERHIAccess::RTV },
        { GBuffer.MotionVector, ERHIAccess::RTV },
        { GBuffer.SceneDepth,   ERHIAccess::DSVWrite }
    };

    TArray<FRDGBufferUsage> BufReads;
    if (WindSpringBuf.IsValid())
    {
        BufReads.push_back({ WindSpringBuf, ERHIAccess::SRVGraphics });
    }

    Builder.AddPass("Vegetation_GBufferDraw", {}, Writes, BufReads, {},
        [this, GBuffer, AssetBatchList = std::move(AssetBatchList),
         ActiveMatBuf, DrawMats = std::move(DrawMats), WindSpringBuf, View, W, H](FRDGPassExecuteContext& Ctx)
    {
        if (!AssetInstancedPSO) return;
        auto& Cmd = Ctx.RHICmdList;

        uint32 WindBufIdx = UINT32_MAX;
        uint32 SpringCount = 0u;
        if (WindSpringBuf.IsValid())
        {
            if (FRHIBufferRef WRef = Ctx.GetBuffer(WindSpringBuf))
            {
                WindBufIdx = WRef->GetBindlessIndex();
                SpringCount = static_cast<uint32>(WRef->GetSize() / sizeof(FWindSpringStateGPU));
            }
        }

        if (ActiveMatBuf && !DrawMats.empty())
        {
            Cmd.UpdateBuffer(ActiveMatBuf, DrawMats.data(), DrawMats.size() * sizeof(FVegetationDrawMatricesGPU));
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
        const uint32 DrawBufIdx = ActiveMatBuf ? ActiveMatBuf->GetBindlessIndex() : 0u;

        // Data-driven GPU Instancing path for any UStaticMesh flagged as foliage
        if (AssetInstancedPSO && !AssetBatchList.empty())
        {
            Cmd.SetGraphicsPipeline(AssetInstancedPSO);
            const uint32 SampIdx = LinearRepeatSampler ? LinearRepeatSampler->GetBindlessIndex() : 0u;
            for (const auto& B : AssetBatchList)
            {
                const auto& LOD0 = B.Mesh->RenderData.LODs[0];
                const auto& Mats = B.Mesh->RenderData.Materials;
                Cmd.BindVertexBuffer(B.Mesh->VertexBuffer, 0);
                Cmd.BindIndexBuffer(B.Mesh->IndexBuffer, 0, true);
                for (const auto& Sec : LOD0.Sections)
                {
                    if (Sec.IndexCount == 0) continue;
                    const auto& M = (Sec.MaterialIndex < Mats.size()) ? Mats[Sec.MaterialIndex] : FMaterialAssetData{};
                    uint32 AlbedoIdx = 0xFFFFu;
                    if (Sec.MaterialIndex < B.Mesh->MaterialAlbedoTextures.size() && B.Mesh->MaterialAlbedoTextures[Sec.MaterialIndex])
                    {
                        AlbedoIdx = B.Mesh->MaterialAlbedoTextures[Sec.MaterialIndex]->GetBindlessIndex();
                    }
                    FVegetationPC PC{};
                    std::memcpy(PC.MVP, View.ViewProjMatrix.Data(), sizeof(PC.MVP));
                    PC.BaseColorAndTime[0] = M.BaseColor[0];
                    PC.BaseColorAndTime[1] = M.BaseColor[1];
                    PC.BaseColorAndTime[2] = M.BaseColor[2];
                    PC.BaseColorAndTime[3] = View.TimeSeconds;
                    PC.TipColorAndWindS[0] = B.LocalMinZ;
                    PC.TipColorAndWindS[1] = B.LocalMaxZ;
                    const uint32 PackedTexSamp = (AlbedoIdx & 0xFFFFu) | ((SampIdx & 0xFFFFu) << 16u);
                    std::memcpy(&PC.TipColorAndWindS[2], &PackedTexSamp, sizeof(uint32));
                    PC.TipColorAndWindS[3] = B.WindStrength;
                    PC.WindParams[0] = B.WindSpeed;
                    PC.WindParams[1] = std::max(M.Roughness, 0.045f);
                    PC.WindParams[2] = static_cast<float>(B.BaseInstance) * 1.37f;
                    const uint32 PackedDraw = (DrawBufIdx << 16u) | (B.BaseInstance & 0xFFFFu);
                    std::memcpy(&PC.WindParams[3], &PackedDraw, sizeof(uint32));
                    const float Cutoff = M.bAlphaMasked ? M.AlphaCutoff : 0.0f;
                    PC.ExtraWind[0] = WindBufIdx;
                    PC.ExtraWind[1] = SpringCount;
                    std::memcpy(&PC.ExtraWind[2], &Cutoff, sizeof(uint32));
                    std::memcpy(&PC.ExtraWind[3], &PC.WindParams[2], sizeof(uint32));
                    Cmd.SetPushConstants(&PC, sizeof(PC));
                    Cmd.DrawIndexed(Sec.IndexCount, B.InstanceCount, Sec.FirstIndex, 0, B.BaseInstance);
                }
            }
        }
        Cmd.EndRendering();
    });
}
