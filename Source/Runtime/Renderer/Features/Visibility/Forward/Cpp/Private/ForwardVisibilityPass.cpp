#include "ForwardVisibilityPass.h"
#include "DynamicRHI.h"
#include "ShaderCompiler.h"

namespace
{
    // 128 bytes exact match for PushConstant limit
    struct FGBufferPushConstants
    {
        float MVP[16];            // 64B
        float BaseColor[3];       // 12B
        uint32 PackTexIndices;    //  4B (low16=Albedo, high16=MetallicRoughness)
        float NormalRow0[3];      // 12B
        float Metallic;           //  4B
        float NormalRow1[3];      // 12B
        float Roughness;          //  4B
        float NormalRow2[3];      // 12B
        uint32 PackSamplerFlags;  //  4B (bits 0..15=Sampler, bit16=AlphaMasked, bits 17..31=Cutoff*32767)
    };
    static_assert(sizeof(FGBufferPushConstants) == 128, "FGBufferPushConstants must be 128 bytes!");
}

FForwardVisibilityPass::FForwardVisibilityPass()
{
    Desc.TypeName = "ForwardVisibilityPass";
    Desc.StageId = "Visibility";
    Desc.DisplayName = LOCTEXT("Pass_ForwardVis", "可见性阶段: 传统前向");
    Desc.Category = LOCTEXT("Cat_Visibility", "可见性");
    Desc.BriefDescription = LOCTEXT("Pass_ForwardVis_Brief", "基于 CPU 视锥剔除与标准光栅化，直接输出标准化 G-Buffer A/B/C、运动向量与反向 Z 深度。");
    Desc.Inputs = {
        { "Scene", LOCTEXT("Pin_Scene", "场景数据"), LOCTEXT("Pin_Scene_Desc", "渲染场景代理集合"), EPassPinDirection::Input, EPassResourceKind::Buffer }
    };
    Desc.Outputs = {
        { "GBufferA",     LOCTEXT("Pin_GBA", "基础色/金属度 (GBufferA)"), LOCTEXT("Pin_GBA_D", "RGB=基础色, A=金属度"), EPassPinDirection::Output, EPassResourceKind::Texture2D, EPixelFormat::R8G8B8A8_UNORM },
        { "GBufferB",     LOCTEXT("Pin_GBB", "法线/粗糙度 (GBufferB)"),   LOCTEXT("Pin_GBB_D", "RG=八面体法线, B=粗糙度, A=高光"), EPassPinDirection::Output, EPassResourceKind::Texture2D, EPixelFormat::R16G16B16A16_UNORM },
        { "GBufferC",     LOCTEXT("Pin_GBC", "AO/着色模型 (GBufferC)"),   LOCTEXT("Pin_GBC_D", "R=AO, G=着色模型 ID"), EPassPinDirection::Output, EPassResourceKind::Texture2D, EPixelFormat::R8G8B8A8_UNORM },
        { "SceneDepth",   LOCTEXT("Pin_Depth", "场景深度 (D32F)"),        LOCTEXT("Pin_Depth_D", "反向 Z 硬件深度缓冲"), EPassPinDirection::Output, EPassResourceKind::Texture2D, EPixelFormat::D32_SFLOAT },
        { "MotionVector", LOCTEXT("Pin_MV", "运动向量"),                  LOCTEXT("Pin_MV_D", "屏幕空间速度场"), EPassPinDirection::Output, EPassResourceKind::Texture2D, EPixelFormat::R16G16_SFLOAT }
    };
    Desc.PrivateResources = {
        { "MeshDrawCommands", LOCTEXT("Res_MDC", "网格绘制指令缓冲"), EPassResourceKind::Buffer, "CPU 排序缓冲", 2 * 1024 * 1024, 0, true }
    };
}

FPassMemoryFootprint FForwardVisibilityPass::GetMemoryFootprint(const FIntPoint& ViewportSize) const
{
    const uint64 Pixels = static_cast<uint64>(ViewportSize.X) * static_cast<uint64>(ViewportSize.Y);
    FPassMemoryFootprint FP;
    FP.CpuPersistentBytes = 2 * 1024 * 1024;
    FP.GpuPersistentBytes = 0;
    // GBufferA(4) + GBufferB(8) + GBufferC(4) + Depth(4) + MV(4) = 24 B/pixel
    FP.GpuTransientEstBytes = Pixels * 24;
    return FP;
}

bool FForwardVisibilityPass::Initialize(FDynamicRHI& RHI)
{
    LinearRepeatSampler = RHI.CreateSampler({ ESamplerFilter::Linear, ESamplerAddressMode::Repeat, 8.0f });

    auto& SCM = FShaderCompilerManager::Get();
    FShaderCompileRequest VSReq{ "/Features/Visibility/Forward/GBufferBasePass.usf", "MainVS", EShaderFrequency::Vertex };
    FShaderCompileRequest PSReq{ "/Features/Visibility/Forward/GBufferBasePass.usf", "MainPS", EShaderFrequency::Pixel };
    const auto VSOut = SCM.CompileShader(VSReq);
    const auto PSOut = SCM.CompileShader(PSReq);
    if (!VSOut.bSuccess || !PSOut.bSuccess)
    {
        return false;
    }

    auto VS = RHI.CreateShader(EShaderFrequency::Vertex, VSOut.SpirvBytes, "MainVS", "ForwardGBuffer_VS");
    auto PS = RHI.CreateShader(EShaderFrequency::Pixel, PSOut.SpirvBytes, "MainPS", "ForwardGBuffer_PS");

    FRHIGraphicsPipelineDesc PDesc;
    PDesc.VertexShader = VS;
    PDesc.PixelShader = PS;
    PDesc.VertexLayout.Stride = sizeof(FStaticMeshVertex);
    PDesc.VertexLayout.Elements = {
        { 0, offsetof(FStaticMeshVertex, Position), EVertexElementType::Float3 },
        { 1, offsetof(FStaticMeshVertex, Normal),   EVertexElementType::Float3 },
        { 3, offsetof(FStaticMeshVertex, UV),       EVertexElementType::Float2 }
    };
    PDesc.ColorAttachmentFormats = {
        EPixelFormat::R8G8B8A8_UNORM,      // GBufferA
        EPixelFormat::R16G16B16A16_UNORM,  // GBufferB
        EPixelFormat::R8G8B8A8_UNORM,      // GBufferC
        EPixelFormat::R16G16_SFLOAT        // MotionVector
    };
    PDesc.DepthAttachmentFormat = EPixelFormat::D32_SFLOAT;
    PDesc.CullMode = ECullMode::None;
    PDesc.bDepthTestEnable = true;
    PDesc.bDepthWriteEnable = true;
    PDesc.DepthCompareOp = ECompareOp::GreaterOrEqual;
    PDesc.DebugName = "ForwardGBufferBasePassPSO";

    BasePassPSO = RHI.CreateGraphicsPipelineState(PDesc);
    return BasePassPSO != nullptr && LinearRepeatSampler != nullptr;
}

void FForwardVisibilityPass::Shutdown()
{
    BasePassPSO.reset();
    LinearRepeatSampler.reset();
}

FGBufferTargets FForwardVisibilityPass::AddToRDG(FRDGBuilder& Builder, const FScene& Scene, const FSceneView& View)
{
    const uint32 W = static_cast<uint32>(View.ViewportSize.X);
    const uint32 H = static_cast<uint32>(View.ViewportSize.Y);
    const ETextureUsageFlags RTFlags = ETextureUsageFlags::RenderTarget | ETextureUsageFlags::Sampled;

    FGBufferTargets Out;
    Out.GBufferA     = Builder.CreateTexture("GBufferA",     { W, H, 1, 1, EPixelFormat::R8G8B8A8_UNORM,     RTFlags | ETextureUsageFlags::Storage });
    Out.GBufferB     = Builder.CreateTexture("GBufferB",     { W, H, 1, 1, EPixelFormat::R16G16B16A16_UNORM, RTFlags | ETextureUsageFlags::Storage });
    Out.GBufferC     = Builder.CreateTexture("GBufferC",     { W, H, 1, 1, EPixelFormat::R8G8B8A8_UNORM,     RTFlags });
    Out.MotionVector = Builder.CreateTexture("MotionVector", { W, H, 1, 1, EPixelFormat::R16G16_SFLOAT,      RTFlags });
    Out.SceneDepth   = Builder.CreateTexture("SceneDepth",   { W, H, 1, 1, EPixelFormat::D32_SFLOAT,         ETextureUsageFlags::DepthStencil | ETextureUsageFlags::Sampled });

    TArray<FRDGTextureUsage> Writes = {
        { Out.GBufferA,     ERHIAccess::RTV },
        { Out.GBufferB,     ERHIAccess::RTV },
        { Out.GBufferC,     ERHIAccess::RTV },
        { Out.MotionVector, ERHIAccess::RTV },
        { Out.SceneDepth,   ERHIAccess::DSVWrite }
    };

    Builder.AddPass("ForwardVisibilityPass", {}, Writes, [this, Out, &Scene, View](FRDGPassExecuteContext& Ctx)
    {
        if (!BasePassPSO) return;

        FRHIRenderingInfo Info;
        Info.RenderArea = View.ViewportSize;
        Info.ColorAttachments = {
            { Ctx.GetTexture(Out.GBufferA),     ELoadOp::Clear, EStoreOp::Store, FLinearColor(0, 0, 0, 0) },
            { Ctx.GetTexture(Out.GBufferB),     ELoadOp::Clear, EStoreOp::Store, FLinearColor(0.5f, 0.5f, 0.5f, 0.5f) },
            { Ctx.GetTexture(Out.GBufferC),     ELoadOp::Clear, EStoreOp::Store, FLinearColor(1, 0, 0, 0) },
            { Ctx.GetTexture(Out.MotionVector), ELoadOp::Clear, EStoreOp::Store, FLinearColor(0, 0, 0, 0) }
        };
        Info.DepthAttachment = { Ctx.GetTexture(Out.SceneDepth), ELoadOp::Clear, EStoreOp::Store, 0.0f };

        auto& Cmd = Ctx.RHICmdList;
        Cmd.BeginRendering(Info);
        Cmd.SetViewport(0, 0, static_cast<float>(View.ViewportSize.X), static_cast<float>(View.ViewportSize.Y));
        Cmd.SetScissor(0, 0, static_cast<uint32>(View.ViewportSize.X), static_cast<uint32>(View.ViewportSize.Y));
        Cmd.SetGraphicsPipeline(BasePassPSO);

        for (const auto& Proxy : Scene.Primitives)
        {
            if (!Proxy || !Proxy->bVisible || !Proxy->Mesh || !Proxy->Mesh->VertexBuffer || !Proxy->Mesh->IndexBuffer)
            {
                continue;
            }
            const auto& LOD0 = Proxy->Mesh->RenderData.LODs[0];
            const FMatrix MVP = View.ViewProjMatrix * Proxy->LocalToWorld;

            Cmd.BindVertexBuffer(Proxy->Mesh->VertexBuffer, 0);
            Cmd.BindIndexBuffer(Proxy->Mesh->IndexBuffer, 0, true);

            for (const auto& Sec : LOD0.Sections)
            {
                FGBufferPushConstants PC{};
                std::memcpy(PC.MVP, MVP.Data(), sizeof(PC.MVP));
                PC.NormalRow0[0] = Proxy->LocalToWorld.M[0][0]; PC.NormalRow0[1] = Proxy->LocalToWorld.M[1][0]; PC.NormalRow0[2] = Proxy->LocalToWorld.M[2][0];
                PC.NormalRow1[0] = Proxy->LocalToWorld.M[0][1]; PC.NormalRow1[1] = Proxy->LocalToWorld.M[1][1]; PC.NormalRow1[2] = Proxy->LocalToWorld.M[2][1];
                PC.NormalRow2[0] = Proxy->LocalToWorld.M[0][2]; PC.NormalRow2[1] = Proxy->LocalToWorld.M[1][2]; PC.NormalRow2[2] = Proxy->LocalToWorld.M[2][2];

                const auto& Mats = Proxy->Mesh->RenderData.Materials;
                uint32 AlbedoIdx = 0xFFFFu;
                uint32 MRIdx = 0xFFFFu;
                bool bAlphaMasked = false;
                float Cutoff = 0.5f;
                if (Sec.MaterialIndex < Mats.size())
                {
                    const auto& M = Mats[Sec.MaterialIndex];
                    PC.BaseColor[0] = M.BaseColor[0];
                    PC.BaseColor[1] = M.BaseColor[1];
                    PC.BaseColor[2] = M.BaseColor[2];
                    PC.Metallic = M.Metallic;
                    PC.Roughness = M.Roughness;
                    bAlphaMasked = M.bAlphaMasked;
                    Cutoff = M.AlphaCutoff;
                    if (Sec.MaterialIndex < Proxy->Mesh->MaterialAlbedoTextures.size() &&
                        Proxy->Mesh->MaterialAlbedoTextures[Sec.MaterialIndex])
                    {
                        AlbedoIdx = Proxy->Mesh->MaterialAlbedoTextures[Sec.MaterialIndex]->GetBindlessIndex() & 0xFFFFu;
                    }
                    if (Sec.MaterialIndex < Proxy->Mesh->MaterialMetallicRoughnessTextures.size() &&
                        Proxy->Mesh->MaterialMetallicRoughnessTextures[Sec.MaterialIndex])
                    {
                        MRIdx = Proxy->Mesh->MaterialMetallicRoughnessTextures[Sec.MaterialIndex]->GetBindlessIndex() & 0xFFFFu;
                    }
                }
                else
                {
                    PC.BaseColor[0] = 0.78f; PC.BaseColor[1] = 0.78f; PC.BaseColor[2] = 0.80f;
                    PC.Metallic = 0.0f;
                    PC.Roughness = 0.55f;
                }
                const uint32 SampIdx = LinearRepeatSampler ? (LinearRepeatSampler->GetBindlessIndex() & 0xFFFFu) : 0u;
                const uint32 Cutoff15 = static_cast<uint32>(std::clamp(Cutoff, 0.0f, 1.0f) * 32767.0f) & 0x7FFFu;
                PC.PackTexIndices = AlbedoIdx | (MRIdx << 16u);
                PC.PackSamplerFlags = SampIdx | (bAlphaMasked ? (1u << 16u) : 0u) | (Cutoff15 << 17u);

                Cmd.SetPushConstants(&PC, sizeof(PC));
                Cmd.DrawIndexed(Sec.IndexCount, 1, Sec.FirstIndex);
            }
        }

        Cmd.EndRendering();
    });

    return Out;
}
