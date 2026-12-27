#include "ToneMappingPass.h"
#include "DynamicRHI.h"
#include "ShaderCompiler.h"

namespace
{
    struct FToneMapPC
    {
        uint32 HDRTexIdx;
        uint32 SamplerIdx;
        float Exposure;
        float Padding;
    };
}

FToneMappingPass::FToneMappingPass()
{
    Desc.TypeName = "ToneMappingPass";
    Desc.StageId = "PostProcess";
    Desc.DisplayName = LOCTEXT("Pass_ToneMap", "后处理链: ACES 色调映射");
    Desc.Category = LOCTEXT("Cat_PostProcess", "后处理");
    Desc.BriefDescription = LOCTEXT("Pass_ToneMap_Brief", "将线性高动态范围场景颜色 (HDR) 经 ACES Filmic 色调映射输出至最终画面。");
    Desc.Inputs = {
        { "SceneColorHDR", LOCTEXT("Pin_HDR", "高动态光照颜色 (HDR)"), LOCTEXT("Pin_HDR_D", ""), EPassPinDirection::Input, EPassResourceKind::Texture2D, EPixelFormat::R16G16B16A16_SFLOAT }
    };
    Desc.Outputs = {
        { "FinalLDR", LOCTEXT("Pin_Final", "最终画面"), LOCTEXT("Pin_Final_D", ""), EPassPinDirection::Output, EPassResourceKind::Texture2D, EPixelFormat::B8G8R8A8_SRGB }
    };
}

FPassMemoryFootprint FToneMappingPass::GetMemoryFootprint(const FIntPoint& /*ViewportSize*/) const
{
    return {};
}

bool FToneMappingPass::Initialize(FDynamicRHI& RHI, EPixelFormat OutputFormat)
{
    LinearSampler = RHI.CreateSampler({ ESamplerFilter::Linear, ESamplerAddressMode::ClampToEdge, 1.0f });

    auto& SCM = FShaderCompilerManager::Get();
    const auto VSOut = SCM.CompileShader({ "/Features/PostProcess/ToneMappingACES.usf", "MainVS", EShaderFrequency::Vertex });
    const auto PSOut = SCM.CompileShader({ "/Features/PostProcess/ToneMappingACES.usf", "MainPS", EShaderFrequency::Pixel });
    if (!VSOut.bSuccess || !PSOut.bSuccess)
    {
        return false;
    }

    auto VS = RHI.CreateShader(EShaderFrequency::Vertex, VSOut.SpirvBytes, "MainVS", "ToneMap_VS");
    auto PS = RHI.CreateShader(EShaderFrequency::Pixel, PSOut.SpirvBytes, "MainPS", "ToneMap_PS");

    FRHIGraphicsPipelineDesc PDesc;
    PDesc.VertexShader = VS;
    PDesc.PixelShader = PS;
    PDesc.ColorAttachmentFormats = { OutputFormat };
    PDesc.DepthAttachmentFormat = EPixelFormat::Unknown;
    PDesc.CullMode = ECullMode::None;
    PDesc.bDepthTestEnable = false;
    PDesc.bDepthWriteEnable = false;
    PDesc.DebugName = "ACESToneMappingPSO";
    ToneMapPSO = RHI.CreateGraphicsPipelineState(PDesc);
    return ToneMapPSO != nullptr;
}

void FToneMappingPass::Shutdown()
{
    ToneMapPSO.reset();
    LinearSampler.reset();
}

void FToneMappingPass::AddToRDG(FRDGBuilder& Builder, FRDGTextureHandle SceneColorHDR, FRDGTextureHandle OutputTarget, const FSceneView& View)
{
    TArray<FRDGTextureUsage> Reads  = { { SceneColorHDR, ERHIAccess::SRVGraphics } };
    TArray<FRDGTextureUsage> Writes = { { OutputTarget, ERHIAccess::RTV } };

    Builder.AddPass("ToneMappingPass", Reads, Writes, [this, SceneColorHDR, OutputTarget, View](FRDGPassExecuteContext& Ctx)
    {
        if (!ToneMapPSO || !LinearSampler) return;
        auto HDRTex = Ctx.GetTexture(SceneColorHDR);
        auto OutTex = Ctx.GetTexture(OutputTarget);

        FRHIRenderingInfo Info;
        Info.RenderArea = View.ViewportSize;
        Info.ColorAttachments = {
            { OutTex, ELoadOp::Clear, EStoreOp::Store, FLinearColor(0, 0, 0, 1) }
        };

        FToneMapPC PC{ HDRTex->GetBindlessIndex(), LinearSampler->GetBindlessIndex(), Exposure, 0.0f };

        auto& Cmd = Ctx.RHICmdList;
        Cmd.BeginRendering(Info);
        Cmd.SetViewport(0, 0, static_cast<float>(View.ViewportSize.X), static_cast<float>(View.ViewportSize.Y));
        Cmd.SetScissor(0, 0, static_cast<uint32>(View.ViewportSize.X), static_cast<uint32>(View.ViewportSize.Y));
        Cmd.SetGraphicsPipeline(ToneMapPSO);
        Cmd.SetPushConstants(&PC, sizeof(PC));
        Cmd.Draw(3);
        Cmd.EndRendering();
    });
}
