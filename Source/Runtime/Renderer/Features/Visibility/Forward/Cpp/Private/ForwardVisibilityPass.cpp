#include "ForwardVisibilityPass.h"
#include "DynamicRHI.h"
#include "ShaderCompiler.h"
#include "SharedGpuTypes.h"

namespace
{
    // 128 bytes exact match for PushConstant limit
    struct FGBufferPushConstants
    {
        float MVP[16];            //  64B
        float NormalRow0[3];      //  12B
        uint32 PackBaseColor;     //   4B (RGBA8 UNORM)
        float NormalRow1[3];      //  12B
        uint32 PackMR;            //   4B (low16=Metallic, high16=Roughness)
        float NormalRow2[3];      //  12B
        uint32 PackTexIndices;    //   4B (low16=Albedo, high16=MetallicRoughness)
        uint32 PackEmissiveRG;    //   4B (low16=f16(Em.r), high16=f16(Em.g))
        uint32 PackEmissiveBTex;  //   4B (low16=f16(Em.b), high16=EmissiveTexIdx)
        uint32 PackSamplerFlags;  //   4B (bits 0..15=Sampler, bit16=AlphaMasked, bits 17..31=Cutoff*32767)
        uint32 Pad;               //   4B
    };
    static_assert(sizeof(FGBufferPushConstants) == 128, "FGBufferPushConstants must be 128 bytes!");

    uint16 FloatToHalf(float Value)
    {
        uint32 Bits = 0;
        std::memcpy(&Bits, &Value, sizeof(Bits));
        const uint32 Sign = (Bits >> 16u) & 0x8000u;
        int32 Exp = static_cast<int32>((Bits >> 23u) & 0xFFu) - 127 + 15;
        uint32 Mant = Bits & 0x7FFFFFu;
        if (Exp <= 0)
        {
            return static_cast<uint16>(Sign);
        }
        if (Exp >= 31)
        {
            return static_cast<uint16>(Sign | 0x7BFFu);
        }
        return static_cast<uint16>(Sign | (static_cast<uint32>(Exp) << 10u) | (Mant >> 13u));
    }

    uint32 PackUnormRGBA8(float R, float G, float B, float A = 1.0f)
    {
        const uint32 R8 = static_cast<uint32>(std::clamp(R, 0.0f, 1.0f) * 255.0f + 0.5f);
        const uint32 G8 = static_cast<uint32>(std::clamp(G, 0.0f, 1.0f) * 255.0f + 0.5f);
        const uint32 B8 = static_cast<uint32>(std::clamp(B, 0.0f, 1.0f) * 255.0f + 0.5f);
        const uint32 A8 = static_cast<uint32>(std::clamp(A, 0.0f, 1.0f) * 255.0f + 0.5f);
        return R8 | (G8 << 8u) | (B8 << 16u) | (A8 << 24u);
    }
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
        { "GBuffer_AlbedoMetallic",  LOCTEXT("Pin_GBuffer_AlbedoMetallic", "基础色/金属度 (AlbedoMetallic)"), LOCTEXT("Pin_GBA_D", "RGB=基础色, A=金属度"), EPassPinDirection::Output, EPassResourceKind::Texture2D, EPixelFormat::R8G8B8A8_UNORM },
        { "GBuffer_NormalRoughness", LOCTEXT("Pin_GBuffer_NormalRoughness", "法线/粗糙度/清漆 (NormalRoughness)"), LOCTEXT("Pin_GBB_D", "RG=八面体法线, B=粗糙度, A=着色模型/清漆"), EPassPinDirection::Output, EPassResourceKind::Texture2D, EPixelFormat::R16G16B16A16_UNORM },
        { "GBuffer_EmissiveAO",      LOCTEXT("Pin_GBuffer_EmissiveAO", "自发光/AO (EmissiveAO)"), LOCTEXT("Pin_GBC_D", "RGB=HDR 自发光, A=AO"), EPassPinDirection::Output, EPassResourceKind::Texture2D, EPixelFormat::R16G16B16A16_SFLOAT },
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
    // GBufferA(4) + GBufferB(8) + GBufferC(8) + Depth(4) + MV(4) = 28 B/pixel
    FP.GpuTransientEstBytes = Pixels * 28;
    return FP;
}

bool FForwardVisibilityPass::Initialize(FDynamicRHI& RHI)
{
    LinearRepeatSampler = RHI.CreateSampler({ ESamplerFilter::Linear, ESamplerAddressMode::Repeat, 8.0f, 0.0f });
    BiasedLinearRepeatSamplers[0] = LinearRepeatSampler;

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
        { 2, offsetof(FStaticMeshVertex, Tangent),  EVertexElementType::Float4 },
        { 3, offsetof(FStaticMeshVertex, UV),       EVertexElementType::Float2 }
    };
    PDesc.ColorAttachmentFormats = {
        EPixelFormat::R8G8B8A8_UNORM,      // GBufferA
        EPixelFormat::R16G16B16A16_UNORM,  // GBufferB
        EPixelFormat::R16G16B16A16_SFLOAT, // GBufferC
        EPixelFormat::R16G16_SFLOAT        // MotionVector
    };
    PDesc.DepthAttachmentFormat = EPixelFormat::D32_SFLOAT;
    PDesc.CullMode = ECullMode::Back;
    PDesc.bFrontCounterClockwise = false;
    PDesc.bDepthTestEnable = true;
    PDesc.bDepthWriteEnable = true;
    PDesc.DepthCompareOp = ECompareOp::Greater;
    PDesc.DebugName = "ForwardGBufferBasePassPSO";

    BasePassPSO = RHI.CreateGraphicsPipelineState(PDesc);
    PDesc.CullMode = ECullMode::None;
    PDesc.DebugName = "ForwardGBufferBasePassDoubleSidedPSO";
    DoubleSidedPSO = RHI.CreateGraphicsPipelineState(PDesc);
    for (uint32 i = 0; i < GMaxFramesInFlight; ++i)
    {
        DrawMatrixBuffers[i] = RHI.CreateBuffer({
            MaxDrawMatrices * sizeof(FForwardDrawMatricesGPU), sizeof(FForwardDrawMatricesGPU),
            EBufferUsageFlags::StorageBuffer | EBufferUsageFlags::CpuVisible,
            FString("Forward_DrawMatrices_") + std::to_string(i)
        });
    }
    return BasePassPSO != nullptr && DoubleSidedPSO != nullptr && LinearRepeatSampler != nullptr && DrawMatrixBuffers[0] != nullptr;
}

void FForwardVisibilityPass::Shutdown()
{
    for (uint32 i = 0; i < GMaxFramesInFlight; ++i)
    {
        DrawMatrixBuffers[i].reset();
    }
    DoubleSidedPSO.reset();
    BasePassPSO.reset();
    for (uint32 i = 0; i < MaxMipBiasSteps; ++i) { BiasedLinearRepeatSamplers[i].reset(); }
    LinearRepeatSampler.reset();
}

FGBufferTargets FForwardVisibilityPass::AddToRDG(FRDGBuilder& Builder, const FScene& Scene, const FSceneView& View, uint64 FrameIndex)
{
    const uint32 W = static_cast<uint32>(View.ViewportSize.X);
    const uint32 H = static_cast<uint32>(View.ViewportSize.Y);
    const ETextureUsageFlags RTFlags = ETextureUsageFlags::RenderTarget | ETextureUsageFlags::Sampled;

    FGBufferTargets Out;
    Out.GBufferA     = Builder.CreateTexture("GBuffer_AlbedoMetallic",  { W, H, 1, 1, EPixelFormat::R8G8B8A8_UNORM,     RTFlags | ETextureUsageFlags::Storage });
    Out.GBufferB     = Builder.CreateTexture("GBuffer_NormalRoughness", { W, H, 1, 1, EPixelFormat::R16G16B16A16_UNORM, RTFlags | ETextureUsageFlags::Storage });
    Out.GBufferC     = Builder.CreateTexture("GBuffer_EmissiveAO",      { W, H, 1, 1, EPixelFormat::R16G16B16A16_SFLOAT, RTFlags });
    Out.MotionVector = Builder.CreateTexture("MotionVector", { W, H, 1, 1, EPixelFormat::R16G16_SFLOAT,      RTFlags });
    Out.SceneDepth   = Builder.CreateTexture("SceneDepth",   { W, H, 1, 1, EPixelFormat::D32_SFLOAT,         ETextureUsageFlags::DepthStencil | ETextureUsageFlags::Sampled });

    TArray<FRDGTextureUsage> Writes = {
        { Out.GBufferA,     ERHIAccess::RTV },
        { Out.GBufferB,     ERHIAccess::RTV },
        { Out.GBufferC,     ERHIAccess::RTV },
        { Out.MotionVector, ERHIAccess::RTV },
        { Out.SceneDepth,   ERHIAccess::DSVWrite }
    };

    const uint32 Slot = static_cast<uint32>(FrameIndex % GMaxFramesInFlight);
    FRHIBufferRef ActiveMatBuf = DrawMatrixBuffers[Slot];
    TArray<FForwardDrawMatricesGPU> DrawMats;
    DrawMats.reserve(Scene.Primitives.size() * 2);
    auto FloatToU32 = [](float V) -> uint32 { uint32 B = 0; std::memcpy(&B, &V, sizeof(B)); return B; };
    for (const auto& Proxy : Scene.Primitives)
    {
        if (!Proxy || !Proxy->bVisible || !Proxy->Mesh || !Proxy->Mesh->VertexBuffer || !Proxy->Mesh->IndexBuffer)
        {
            continue;
        }
        const auto& LOD0 = Proxy->Mesh->RenderData.LODs[0];
        const auto& Mats = Proxy->Mesh->RenderData.Materials;
        const FMatrix CurrUnjit = View.ViewProjMatrixUnjittered * Proxy->LocalToWorld;
        const FMatrix PrevUnjit = View.PrevViewProjMatrixUnjittered * Proxy->PrevLocalToWorld;
        for (const auto& Sec : LOD0.Sections)
        {
            if (Sec.MaterialIndex < Mats.size() && Mats[Sec.MaterialIndex].IsTranslucent())
            {
                continue;
            }
            if (DrawMats.size() >= MaxDrawMatrices) break;
            FForwardDrawMatricesGPU DM{};
            DM.CurrMVPUnjit.StoreFrom(CurrUnjit);
            DM.PrevMVPUnjit.StoreFrom(PrevUnjit);
            uint32 NormalTexIdx = 0xFFFFu;
            float NormalScale = 1.0f;
            float ShadingModelId = 0.0f;
            float ClearCoat = 0.0f;
            float ClearCoatRoughness = 0.1f;
            if (Sec.MaterialIndex < Mats.size())
            {
                const auto& M = Mats[Sec.MaterialIndex];
                ShadingModelId = static_cast<float>(static_cast<uint32>(M.ShadingModel)) / 255.0f;
                ClearCoat = M.ClearCoatFactor;
                ClearCoatRoughness = M.ClearCoatRoughness;
                if (Sec.MaterialIndex < Proxy->Mesh->MaterialNormalTextures.size() &&
                    Proxy->Mesh->MaterialNormalTextures[Sec.MaterialIndex])
                {
                    NormalTexIdx = Proxy->Mesh->MaterialNormalTextures[Sec.MaterialIndex]->GetBindlessIndex() & 0xFFFFu;
                }
            }
            const uint32 Coat16  = static_cast<uint32>(std::clamp(ClearCoat, 0.0f, 1.0f) * 65535.0f + 0.5f);
            const uint32 CoatR16 = static_cast<uint32>(std::clamp(ClearCoatRoughness, 0.0f, 1.0f) * 65535.0f + 0.5f);
            DM.ExtraParams[0] = NormalTexIdx;
            DM.ExtraParams[1] = FloatToU32(NormalScale);
            DM.ExtraParams[2] = FloatToU32(ShadingModelId);
            DM.ExtraParams[3] = Coat16 | (CoatR16 << 16u);
            DrawMats.push_back(DM);
        }
    }

    Builder.AddPass("ForwardVisibilityPass", {}, Writes, [this, Out, &Scene, View, ActiveMatBuf, DrawMats = std::move(DrawMats)](FRDGPassExecuteContext& Ctx)
    {
        if (!BasePassPSO) return;

        auto& Cmd = Ctx.RHICmdList;
        if (ActiveMatBuf && !DrawMats.empty())
        {
            Cmd.UpdateBuffer(ActiveMatBuf, DrawMats.data(), DrawMats.size() * sizeof(FForwardDrawMatricesGPU));
        }

        FRHIRenderingInfo Info;
        Info.RenderArea = View.ViewportSize;
        Info.ColorAttachments = {
            { Ctx.GetTexture(Out.GBufferA),     ELoadOp::Clear, EStoreOp::Store, FLinearColor(0, 0, 0, 0) },
            { Ctx.GetTexture(Out.GBufferB),     ELoadOp::Clear, EStoreOp::Store, FLinearColor(0.5f, 0.5f, 0.5f, 32768.0f / 65535.0f) },
            { Ctx.GetTexture(Out.GBufferC),     ELoadOp::Clear, EStoreOp::Store, FLinearColor(0, 0, 0, 1) },
            { Ctx.GetTexture(Out.MotionVector), ELoadOp::Clear, EStoreOp::Store, FLinearColor(0, 0, 0, 0) }
        };
        Info.DepthAttachment = { Ctx.GetTexture(Out.SceneDepth), ELoadOp::Clear, EStoreOp::Store, 0.0f };

        Cmd.BeginRendering(Info);
        Cmd.SetViewport(0, 0, static_cast<float>(View.ViewportSize.X), static_cast<float>(View.ViewportSize.Y));
        Cmd.SetScissor(0, 0, static_cast<uint32>(View.ViewportSize.X), static_cast<uint32>(View.ViewportSize.Y));
        Cmd.SetGraphicsPipeline(BasePassPSO);

        const uint32 DrawBufIdx = ActiveMatBuf ? ActiveMatBuf->GetBindlessIndex() : 0u;
        uint32 DrawIdx = 0u;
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
                const auto& Mats = Proxy->Mesh->RenderData.Materials;
                if (Sec.MaterialIndex < Mats.size() && Mats[Sec.MaterialIndex].IsTranslucent())
                {
                    continue;
                }
                const uint32 SafeDrawIdx = (DrawIdx < DrawMats.size()) ? DrawIdx : 0u;
                ++DrawIdx;
                FGBufferPushConstants PC{};
                std::memcpy(PC.MVP, MVP.Data(), sizeof(PC.MVP));
                const FVector C0(Proxy->LocalToWorld.M[0][0], Proxy->LocalToWorld.M[0][1], Proxy->LocalToWorld.M[0][2]);
                const FVector C1(Proxy->LocalToWorld.M[1][0], Proxy->LocalToWorld.M[1][1], Proxy->LocalToWorld.M[1][2]);
                const FVector C2(Proxy->LocalToWorld.M[2][0], Proxy->LocalToWorld.M[2][1], Proxy->LocalToWorld.M[2][2]);
                const FVector R0 = FVector::CrossProduct(C1, C2);
                const FVector R1 = FVector::CrossProduct(C2, C0);
                const FVector R2 = FVector::CrossProduct(C0, C1);
                const float Det = FVector::DotProduct(C0, R0);
                const float Sign = (Det < 0.0f) ? -1.0f : 1.0f;
                PC.NormalRow0[0] = R0.X * Sign; PC.NormalRow0[1] = R1.X * Sign; PC.NormalRow0[2] = R2.X * Sign;
                PC.NormalRow1[0] = R0.Y * Sign; PC.NormalRow1[1] = R1.Y * Sign; PC.NormalRow1[2] = R2.Y * Sign;
                PC.NormalRow2[0] = R0.Z * Sign; PC.NormalRow2[1] = R1.Z * Sign; PC.NormalRow2[2] = R2.Z * Sign;
                uint32 AlbedoIdx = 0xFFFFu;
                uint32 MRIdx = 0xFFFFu;
                uint32 EmissiveIdx = 0xFFFFu;
                float BaseR = 0.78f, BaseG = 0.78f, BaseB = 0.80f;
                float Metallic = 0.0f, Roughness = 0.55f;
                float EmR = 0.0f, EmG = 0.0f, EmB = 0.0f;
                bool bAlphaMasked = false;
                bool bDoubleSided = false;
                float Cutoff = 0.5f;
                if (Sec.MaterialIndex < Mats.size())
                {
                    const auto& M = Mats[Sec.MaterialIndex];
                    BaseR = M.BaseColor[0]; BaseG = M.BaseColor[1]; BaseB = M.BaseColor[2];
                    Metallic = M.Metallic;
                    Roughness = M.Roughness;
                    EmR = M.EmissiveColor[0]; EmG = M.EmissiveColor[1]; EmB = M.EmissiveColor[2];
                    bAlphaMasked = M.bAlphaMasked;
                    bDoubleSided = M.bDoubleSided || M.bAlphaMasked;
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
                    if (Sec.MaterialIndex < Proxy->Mesh->MaterialEmissiveTextures.size() &&
                        Proxy->Mesh->MaterialEmissiveTextures[Sec.MaterialIndex])
                    {
                        EmissiveIdx = Proxy->Mesh->MaterialEmissiveTextures[Sec.MaterialIndex]->GetBindlessIndex() & 0xFFFFu;
                    }
                }
                PC.PackBaseColor = PackUnormRGBA8(BaseR, BaseG, BaseB, 1.0f);
                const uint32 M16 = static_cast<uint32>(std::clamp(Metallic, 0.0f, 1.0f) * 65535.0f + 0.5f);
                const uint32 R16 = static_cast<uint32>(std::clamp(Roughness, 0.0f, 1.0f) * 65535.0f + 0.5f);
                PC.PackMR = M16 | (R16 << 16u);
                const FRHISamplerRef ActiveSamp = GetMaterialLinearSampler(View.MipLodBias);
                const uint32 SampIdx = ActiveSamp ? (ActiveSamp->GetBindlessIndex() & 0xFFFFu) : 0u;
                const uint32 Cutoff15 = static_cast<uint32>(std::clamp(Cutoff, 0.0f, 1.0f) * 32767.0f) & 0x7FFFu;
                PC.PackTexIndices = AlbedoIdx | (MRIdx << 16u);
                PC.PackEmissiveRG = static_cast<uint32>(FloatToHalf(EmR)) | (static_cast<uint32>(FloatToHalf(EmG)) << 16u);
                PC.PackEmissiveBTex = static_cast<uint32>(FloatToHalf(EmB)) | (EmissiveIdx << 16u);
                PC.PackSamplerFlags = SampIdx | (bAlphaMasked ? (1u << 16u) : 0u) | (Cutoff15 << 17u);
                PC.Pad = (DrawBufIdx << 16u) | (SafeDrawIdx & 0xFFFFu);

                Cmd.SetGraphicsPipeline((bDoubleSided && DoubleSidedPSO) ? DoubleSidedPSO : BasePassPSO);
                Cmd.SetPushConstants(&PC, sizeof(PC));
                Cmd.DrawIndexed(Sec.IndexCount, 1, Sec.FirstIndex);
            }
        }

        Cmd.EndRendering();
    });

    return Out;
}

FRHISamplerRef FForwardVisibilityPass::GetMaterialLinearSampler(float MipLodBias)
{
    if (MipLodBias >= -0.05f || !GDynamicRHI)
    {
        return LinearRepeatSampler;
    }
    const float Clamped = std::clamp(-MipLodBias, 0.0f, 3.0f);
    const uint32 Step = std::min(MaxMipBiasSteps - 1u, static_cast<uint32>(std::round(Clamped * 4.0f)));
    if (Step == 0u)
    {
        return LinearRepeatSampler;
    }
    if (!BiasedLinearRepeatSamplers[Step])
    {
        const float QuantizedBias = -0.25f * static_cast<float>(Step);
        BiasedLinearRepeatSamplers[Step] = GDynamicRHI->CreateSampler(
            { ESamplerFilter::Linear, ESamplerAddressMode::Repeat, 8.0f, QuantizedBias });
    }
    return BiasedLinearRepeatSamplers[Step] ? BiasedLinearRepeatSamplers[Step] : LinearRepeatSampler;
}
