#include "VegetationPass.h"
#include "DynamicRHI.h"
#include "ShaderCompiler.h"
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
        float WindParams[4];        // x = WindSpeed, y = Roughness, z = InstancePhase, w = 0
    };
    static_assert(sizeof(FVegetationPC) == 112, "FVegetationPC must fit in 128B push constants");
}

bool FVegetationPass::BuildProceduralFoliage(FDynamicRHI& RHI)
{
    TArray<FFoliageVertex> Verts;
    TArray<uint32> Indices;

    constexpr uint32 BladeCount = 32;
    constexpr uint32 Segments = 4;

    for (uint32 b = 0; b < BladeCount; ++b)
    {
        const float Angle = (static_cast<float>(b) / static_cast<float>(BladeCount)) * 2.0f * UNICORN_PI + (b % 3) * 0.21f;
        const float RingR = 6.0f + static_cast<float>(b % 4) * 9.0f;
        const float Height = 68.0f + static_cast<float>(b % 5) * 14.0f;
        const float ArchOut = 32.0f + static_cast<float>(b % 3) * 18.0f;
        const float BaseW = 7.5f;

        const float DirX = std::cos(Angle);
        const float DirY = std::sin(Angle);
        const float SideX = -DirY;
        const float SideY = DirX;

        const uint32 BaseV = static_cast<uint32>(Verts.size());
        for (uint32 s = 0; s <= Segments; ++s)
        {
            const float T = static_cast<float>(s) / static_cast<float>(Segments);
            const float Width = BaseW * (1.0f - T * 0.88f);
            const float R = RingR + ArchOut * (T * T);
            const float Z = Height * (T - 0.18f * T * T);

            const float Cx = DirX * R;
            const float Cy = DirY * R;
            const FVector UpN = FVector(-DirX * 0.35f, -DirY * 0.35f, 0.94f).GetSafeNormal();

            Verts.push_back({ { Cx - SideX * Width, Cy - SideY * Width, Z }, { UpN.X, UpN.Y, UpN.Z }, { 0.0f, T } });
            Verts.push_back({ { Cx + SideX * Width, Cy + SideY * Width, Z }, { UpN.X, UpN.Y, UpN.Z }, { 1.0f, T } });
        }

        for (uint32 s = 0; s < Segments; ++s)
        {
            const uint32 I0 = BaseV + s * 2;
            Indices.push_back(I0 + 0); Indices.push_back(I0 + 1); Indices.push_back(I0 + 2);
            Indices.push_back(I0 + 1); Indices.push_back(I0 + 3); Indices.push_back(I0 + 2);
        }
    }

    IndexCount = static_cast<uint32>(Indices.size());

    VertexBuffer = RHI.CreateBuffer({
        static_cast<uint64>(Verts.size() * sizeof(FFoliageVertex)), sizeof(FFoliageVertex),
        EBufferUsageFlags::VertexBuffer | EBufferUsageFlags::CpuVisible,
        "Vegetation_VB"
    });
    IndexBuffer = RHI.CreateBuffer({
        static_cast<uint64>(Indices.size() * sizeof(uint32)), sizeof(uint32),
        EBufferUsageFlags::IndexBuffer | EBufferUsageFlags::CpuVisible,
        "Vegetation_IB"
    });
    if (!VertexBuffer || !IndexBuffer) return false;
    VertexBuffer->UpdateData(Verts.data(), static_cast<uint64>(Verts.size() * sizeof(FFoliageVertex)));
    IndexBuffer->UpdateData(Indices.data(), static_cast<uint64>(Indices.size() * sizeof(uint32)));
    return true;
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
    PDesc.VertexShader = RHI.CreateShader(EShaderFrequency::Vertex, VSOut.SpirvBytes, "MainVS", "Vegetation_VS");
    PDesc.PixelShader  = RHI.CreateShader(EShaderFrequency::Pixel,  PSOut.SpirvBytes, "MainPS", "Vegetation_PS");
    PDesc.VertexLayout = Layout;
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
    GBufferPSO = RHI.CreateGraphicsPipelineState(PDesc);

    struct FVegetationDrawMatricesGPU
    {
        float CurrMVPUnjit[16];
        float PrevMVPUnjit[16];
        float PrevTime;
        float Pad[3];
    };
    static_assert(sizeof(FVegetationDrawMatricesGPU) == 144, "FVegetationDrawMatricesGPU must be 144 bytes");

    for (uint32 i = 0; i < GMaxFramesInFlight; ++i)
    {
        DrawMatrixBuffers[i] = RHI.CreateBuffer({
            MaxClusters * sizeof(FVegetationDrawMatricesGPU), sizeof(FVegetationDrawMatricesGPU),
            EBufferUsageFlags::StorageBuffer | EBufferUsageFlags::CpuVisible,
            FString("Vegetation_DrawMatrices_") + std::to_string(i)
        });
    }

    return GBufferPSO && BuildProceduralFoliage(RHI) && DrawMatrixBuffers[0];
}

void FVegetationPass::Shutdown()
{
    for (uint32 i = 0; i < GMaxFramesInFlight; ++i)
    {
        DrawMatrixBuffers[i].reset();
    }
    IndexBuffer.reset();
    VertexBuffer.reset();
    GBufferPSO.reset();
    IndexCount = 0;
}

void FVegetationPass::AddToRDG(
    FRDGBuilder& Builder,
    const FGBufferTargets& GBuffer,
    const FScene& Scene,
    const FSceneView& View,
    uint64 FrameIndex)
{
    if (!GBufferPSO || !VertexBuffer || !IndexBuffer || Scene.VegetationClusters.empty())
    {
        return;
    }

    const uint32 W = static_cast<uint32>(std::max(1, View.ViewportSize.X));
    const uint32 H = static_cast<uint32>(std::max(1, View.ViewportSize.Y));
    const TArray<FVegetationClusterData> Clusters = Scene.VegetationClusters;
    const uint32 Count = static_cast<uint32>(std::min<size_t>(Clusters.size(), MaxClusters));
    const uint32 Slot = static_cast<uint32>(FrameIndex % GMaxFramesInFlight);
    FRHIBufferRef ActiveMatBuf = DrawMatrixBuffers[Slot];

    struct FVegetationDrawMatricesGPU
    {
        float CurrMVPUnjit[16];
        float PrevMVPUnjit[16];
        float PrevTime;
        float Pad[3];
    };
    TArray<FVegetationDrawMatricesGPU> DrawMats(Count);
    for (uint32 i = 0; i < Count; ++i)
    {
        const FMatrix CurrUnjit = View.ViewProjMatrixUnjittered * Clusters[i].LocalToWorld;
        const FMatrix PrevUnjit = View.PrevViewProjMatrixUnjittered * Clusters[i].PrevLocalToWorld;
        std::memcpy(DrawMats[i].CurrMVPUnjit, CurrUnjit.Data(), 64);
        std::memcpy(DrawMats[i].PrevMVPUnjit, PrevUnjit.Data(), 64);
        DrawMats[i].PrevTime = View.PrevTimeSeconds;
        DrawMats[i].Pad[0] = DrawMats[i].Pad[1] = DrawMats[i].Pad[2] = 0.0f;
    }

    TArray<FRDGTextureUsage> Writes = {
        { GBuffer.GBufferA,     ERHIAccess::RTV },
        { GBuffer.GBufferB,     ERHIAccess::RTV },
        { GBuffer.GBufferC,     ERHIAccess::RTV },
        { GBuffer.MotionVector, ERHIAccess::RTV },
        { GBuffer.SceneDepth,   ERHIAccess::DSVWrite }
    };

    Builder.AddPass("Vegetation_GBufferDraw", {}, Writes,
        [this, GBuffer, Clusters, Count, ActiveMatBuf, DrawMats = std::move(DrawMats), View, W, H](FRDGPassExecuteContext& Ctx)
    {
        if (!GBufferPSO || !VertexBuffer || !IndexBuffer) return;
        auto& Cmd = Ctx.RHICmdList;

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
        Cmd.SetGraphicsPipeline(GBufferPSO);
        Cmd.BindVertexBuffer(VertexBuffer, 0);
        Cmd.BindIndexBuffer(IndexBuffer, 0, true);

        const uint32 DrawBufIdx = ActiveMatBuf ? ActiveMatBuf->GetBindlessIndex() : 0u;
        for (uint32 i = 0; i < Count; ++i)
        {
            const auto& V = Clusters[i];
            const FMatrix MVP = View.ViewProjMatrix * V.LocalToWorld;
            FVegetationPC PC{};
            std::memcpy(PC.MVP, MVP.Data(), sizeof(PC.MVP));
            PC.BaseColorAndTime[0] = V.BaseColor.X;
            PC.BaseColorAndTime[1] = V.BaseColor.Y;
            PC.BaseColorAndTime[2] = V.BaseColor.Z;
            PC.BaseColorAndTime[3] = View.TimeSeconds;
            PC.TipColorAndWindS[0] = V.TipColor.X;
            PC.TipColorAndWindS[1] = V.TipColor.Y;
            PC.TipColorAndWindS[2] = V.TipColor.Z;
            PC.TipColorAndWindS[3] = V.WindStrength;
            PC.WindParams[0] = V.WindSpeed;
            PC.WindParams[1] = V.Roughness;
            PC.WindParams[2] = static_cast<float>(i) * 1.73f;
            const uint32 PackedDraw = (DrawBufIdx << 16u) | (i & 0xFFFFu);
            std::memcpy(&PC.WindParams[3], &PackedDraw, sizeof(uint32));
            Cmd.SetPushConstants(&PC, sizeof(PC));
            Cmd.DrawIndexed(IndexCount, 1u, 0u, 0, 0u);
        }
        Cmd.EndRendering();
    });
}
