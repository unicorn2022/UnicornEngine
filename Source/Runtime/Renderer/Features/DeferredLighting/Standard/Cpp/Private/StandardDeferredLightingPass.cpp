#include "StandardDeferredLightingPass.h"
#include "DynamicRHI.h"
#include "ShaderCompiler.h"

namespace
{
    // 128 bytes exact match for PushConstant limit
    struct FDeferredLightPC
    {
        float InvViewProj[16];     // 64B
        float CameraPos[3];        // 12B
        uint32 PackGBufferAB;      //  4B (low16=GBufferA, high16=GBufferB)
        float LightPosOrDir[3];    // 12B (Dir for directional, Pos cm for point)
        uint32 PackGBufferCD;      //  4B (low16=GBufferC, high16=Depth)
        float LightColor[3];       // 12B
        uint32 SamplerIdx;         //  4B
        float Intensity;           //  4B
        float Radius;              //  4B (0 = directional)
        uint32 ShadowDataBufIdx;   //  4B (UINT32_MAX = disabled)
        float NearZ;               //  4B
    };
    static_assert(sizeof(FDeferredLightPC) == 128, "FDeferredLightPC must be 128 bytes!");
}

FStandardDeferredLightingPass::FStandardDeferredLightingPass()
{
    Desc.TypeName = "StandardDeferredLightingPass";
    Desc.StageId = "DeferredLighting";
    Desc.DisplayName = LOCTEXT("Pass_StdDef", "延迟光照阶段: 标准延迟");
    Desc.Category = LOCTEXT("Cat_Deferred", "延迟着色");
    Desc.BriefDescription = LOCTEXT("Pass_StdDef_Brief", "全屏方向光 PBR 着色结合局部动态点光源 Additive 叠加，输出高动态范围场景颜色 SceneColorHDR。");
    Desc.Inputs = {
        { "GBuffer_AlbedoMetallic",  LOCTEXT("Pin_GBuffer_AlbedoMetallic", "基础色/金属度 (AlbedoMetallic)"), LOCTEXT("Pin_GBA_D", ""), EPassPinDirection::Input, EPassResourceKind::Texture2D, EPixelFormat::R8G8B8A8_UNORM },
        { "GBuffer_NormalRoughness", LOCTEXT("Pin_GBuffer_NormalRoughness", "法线/粗糙度/清漆 (NormalRoughness)"), LOCTEXT("Pin_GBB_D", ""), EPassPinDirection::Input, EPassResourceKind::Texture2D, EPixelFormat::R16G16B16A16_UNORM },
        { "GBuffer_EmissiveAO",      LOCTEXT("Pin_GBuffer_EmissiveAO", "自发光/AO (EmissiveAO)"), LOCTEXT("Pin_GBC_D", ""), EPassPinDirection::Input, EPassResourceKind::Texture2D, EPixelFormat::R16G16B16A16_SFLOAT },
        { "SceneDepth", LOCTEXT("Pin_Depth", "场景深度 (D32F)"),        LOCTEXT("Pin_Depth_D", ""), EPassPinDirection::Input, EPassResourceKind::Texture2D, EPixelFormat::D32_SFLOAT }
    };
    Desc.Outputs = {
        { "SceneColorHDR", LOCTEXT("Pin_HDR", "高动态光照颜色 (HDR)"), LOCTEXT("Pin_HDR_D", "线性 HDR 场景颜色"), EPassPinDirection::Output, EPassResourceKind::Texture2D, EPixelFormat::R16G16B16A16_SFLOAT }
    };
    Desc.PrivateResources = {};
}

FPassMemoryFootprint FStandardDeferredLightingPass::GetMemoryFootprint(const FIntPoint& ViewportSize) const
{
    const uint64 Pixels = static_cast<uint64>(ViewportSize.X) * static_cast<uint64>(ViewportSize.Y);
    FPassMemoryFootprint FP;
    FP.CpuPersistentBytes = 0;
    FP.GpuPersistentBytes = 0;
    FP.GpuTransientEstBytes = Pixels * 8; // RGBA16F
    return FP;
}

bool FStandardDeferredLightingPass::Initialize(FDynamicRHI& RHI)
{
    PointSampler = RHI.CreateSampler({ ESamplerFilter::Nearest, ESamplerAddressMode::ClampToEdge, 1.0f });

    auto& SCM = FShaderCompilerManager::Get();
    const auto VSOut = SCM.CompileShader({ "/Features/DeferredLighting/Standard/StandardDeferredLighting.usf", "MainVS", EShaderFrequency::Vertex });
    const auto PSOut = SCM.CompileShader({ "/Features/DeferredLighting/Standard/StandardDeferredLighting.usf", "MainPS", EShaderFrequency::Pixel });
    if (!VSOut.bSuccess || !PSOut.bSuccess)
    {
        return false;
    }

    auto VS = RHI.CreateShader(EShaderFrequency::Vertex, VSOut.SpirvBytes, "MainVS", "StdDeferred_VS");
    auto PS = RHI.CreateShader(EShaderFrequency::Pixel, PSOut.SpirvBytes, "MainPS", "StdDeferred_PS");

    FRHIGraphicsPipelineDesc PDesc;
    PDesc.VertexShader = VS;
    PDesc.PixelShader = PS;
    PDesc.ColorAttachmentFormats = { EPixelFormat::R16G16B16A16_SFLOAT };
    PDesc.DepthAttachmentFormat = EPixelFormat::Unknown;
    PDesc.CullMode = ECullMode::None;
    PDesc.bDepthTestEnable = false;
    PDesc.bDepthWriteEnable = false;
    PDesc.bAdditiveBlend = false;
    PDesc.DebugName = "StdDeferredDirectionalPSO";
    DirectionalPSO = RHI.CreateGraphicsPipelineState(PDesc);

    PDesc.bAdditiveBlend = true;
    PDesc.DebugName = "StdDeferredPointAdditivePSO";
    PointLightAdditivePSO = RHI.CreateGraphicsPipelineState(PDesc);

    return DirectionalPSO && PointLightAdditivePSO;
}

void FStandardDeferredLightingPass::Shutdown()
{
    PointLightAdditivePSO.reset();
    DirectionalPSO.reset();
    PointSampler.reset();
}

FRDGTextureHandle FStandardDeferredLightingPass::AddToRDG(
    FRDGBuilder& Builder,
    const FGBufferTargets& GBuffer,
    const FScene& Scene,
    const FSceneView& View,
    const FCascadedShadowData* ShadowData,
    bool bSuppressDiffuseIBL)
{
    const uint32 W = static_cast<uint32>(View.ViewportSize.X);
    const uint32 H = static_cast<uint32>(View.ViewportSize.Y);

    FRDGTextureHandle SceneHDR = Builder.CreateTexture("SceneColorHDR",
        { W, H, 1, 1, EPixelFormat::R16G16B16A16_SFLOAT, ETextureUsageFlags::RenderTarget | ETextureUsageFlags::Sampled });

    TArray<FRDGTextureUsage> Reads = {
        { GBuffer.GBufferA,   ERHIAccess::SRVGraphics },
        { GBuffer.GBufferB,   ERHIAccess::SRVGraphics },
        { GBuffer.GBufferC,   ERHIAccess::SRVGraphics },
        { GBuffer.SceneDepth, ERHIAccess::SRVGraphics }
    };
    FRHIBufferRef ShadowDataBuf;
    TArray<FRDGBufferUsage> BufReads;
    if (ShadowData && ShadowData->ShadowDataBuffer)
    {
        if (ShadowData->ShadowAtlas.IsValid())
        {
            Reads.push_back({ ShadowData->ShadowAtlas, ERHIAccess::SRVGraphics });
        }
        if (ShadowData->LocalShadowAtlas.IsValid())
        {
            Reads.push_back({ ShadowData->LocalShadowAtlas, ERHIAccess::SRVGraphics });
        }
        if (ShadowData->ContactShadowMask.IsValid())
        {
            Reads.push_back({ ShadowData->ContactShadowMask, ERHIAccess::SRVGraphics });
        }
        if (ShadowData->VSMPageTable.IsValid())
        {
            BufReads.push_back({ ShadowData->VSMPageTable, ERHIAccess::SRVGraphics });
        }
        if (ShadowData->VSMPhysicalPool.IsValid())
        {
            BufReads.push_back({ ShadowData->VSMPhysicalPool, ERHIAccess::SRVGraphics });
        }
        ShadowDataBuf = ShadowData->ShadowDataBuffer;
    }
    TArray<FRDGTextureUsage> Writes = {
        { SceneHDR, ERHIAccess::RTV }
    };

    TArray<int32> PointSlots = ShadowData ? ShadowData->PointLightShadowSlots : TArray<int32>{};
    Builder.AddPass("StandardDeferredLightingPass", Reads, Writes, BufReads, {}, [this, GBuffer, SceneHDR, ShadowDataBuf, PointSlots = std::move(PointSlots), &Scene, View, bSuppressDiffuseIBL](FRDGPassExecuteContext& Ctx)
    {
        if (!DirectionalPSO || !PointLightAdditivePSO || !PointSampler) return;

        auto TexA = Ctx.GetTexture(GBuffer.GBufferA);
        auto TexB = Ctx.GetTexture(GBuffer.GBufferB);
        auto TexC = Ctx.GetTexture(GBuffer.GBufferC);
        auto TexD = Ctx.GetTexture(GBuffer.SceneDepth);
        auto TexOut = Ctx.GetTexture(SceneHDR);

        FRHIRenderingInfo Info;
        Info.RenderArea = View.ViewportSize;
        Info.ColorAttachments = {
            { TexOut, ELoadOp::Clear, EStoreOp::Store, FLinearColor(0.0f, 0.0f, 0.0f, 1.0f) }
        };

        auto& Cmd = Ctx.RHICmdList;
        Cmd.BeginRendering(Info);
        Cmd.SetViewport(0, 0, static_cast<float>(View.ViewportSize.X), static_cast<float>(View.ViewportSize.Y));
        Cmd.SetScissor(0, 0, static_cast<uint32>(View.ViewportSize.X), static_cast<uint32>(View.ViewportSize.Y));

        // 1. Directional light (CSM soft shadow) + sky hemisphere ambient
        FDeferredLightPC PC{};
        std::memcpy(PC.InvViewProj, View.InvViewProjMatrix.Data(), sizeof(PC.InvViewProj));
        PC.CameraPos[0] = View.CameraPosition.X;
        PC.CameraPos[1] = View.CameraPosition.Y;
        PC.CameraPos[2] = View.CameraPosition.Z;
        PC.PackGBufferAB = (TexA->GetBindlessIndex() & 0xFFFFu) | ((TexB->GetBindlessIndex() & 0xFFFFu) << 16u);
        PC.PackGBufferCD = (TexC->GetBindlessIndex() & 0xFFFFu) | ((TexD->GetBindlessIndex() & 0xFFFFu) << 16u);
        PC.SamplerIdx  = (PointSampler->GetBindlessIndex() & 0xFFFFu) | ((bSuppressDiffuseIBL ? 1u : 0u) << 16u);
        PC.ShadowDataBufIdx = ShadowDataBuf ? ShadowDataBuf->GetBindlessIndex() : UINT32_MAX;
        PC.NearZ = View.NearZ;

        const FVector LightDir = (-Scene.DirectionalLight.Direction).GetSafeNormal();
        PC.LightPosOrDir[0] = LightDir.X; PC.LightPosOrDir[1] = LightDir.Y; PC.LightPosOrDir[2] = LightDir.Z;
        PC.LightColor[0] = Scene.DirectionalLight.Color.X;
        PC.LightColor[1] = Scene.DirectionalLight.Color.Y;
        PC.LightColor[2] = Scene.DirectionalLight.Color.Z;
        PC.Intensity = Scene.DirectionalLight.bEnabled ? Scene.DirectionalLight.Intensity : 0.0f;
        PC.Radius = 0.0f; // 0 marks directional light

        Cmd.SetGraphicsPipeline(DirectionalPSO);
        Cmd.SetPushConstants(&PC, sizeof(PC));
        Cmd.Draw(3);

        // 2. Dynamic local point lights via Additive blending
        if (!Scene.PointLights.empty())
        {
            Cmd.SetGraphicsPipeline(PointLightAdditivePSO);
            const uint32 BaseSampPacked = (PointSampler->GetBindlessIndex() & 0xFFFFu) | ((bSuppressDiffuseIBL ? 1u : 0u) << 16u);
            for (size_t i = 0; i < Scene.PointLights.size(); ++i)
            {
                const auto& PL = Scene.PointLights[i];
                const int32 SSlot = (i < PointSlots.size()) ? PointSlots[i] : -1;
                const uint32 EncodedSlot = (SSlot >= 0) ? static_cast<uint32>(SSlot + 1) : 0u;
                PC.SamplerIdx = BaseSampPacked | ((EncodedSlot & 0xFFu) << 17u);
                PC.LightPosOrDir[0] = PL.Position.X;
                PC.LightPosOrDir[1] = PL.Position.Y;
                PC.LightPosOrDir[2] = PL.Position.Z;
                PC.LightColor[0] = PL.Color.X;
                PC.LightColor[1] = PL.Color.Y;
                PC.LightColor[2] = PL.Color.Z;
                PC.Intensity = PL.Intensity;
                PC.Radius = PL.Radius;

                Cmd.SetPushConstants(&PC, sizeof(PC));
                Cmd.Draw(3);
            }
        }

        Cmd.EndRendering();
    });

    return SceneHDR;
}
