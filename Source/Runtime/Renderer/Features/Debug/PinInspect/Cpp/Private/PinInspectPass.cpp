#include "PinInspectPass.h"
#include "DynamicRHI.h"
#include "ShaderCompiler.h"

namespace
{
    struct FPinInspectPC
    {
        uint32 TexIdx;
        uint32 SamplerIdx;
        uint32 InspectMode;
        float NearZ;
        float Exposure;
        float Pad0;
        float Pad1;
        float Pad2;
    };
    static_assert(sizeof(FPinInspectPC) == 32, "FPinInspectPC must be 32 bytes");
}

FPinInspectPass::FPinInspectPass()
{
    Desc.TypeName = "PinInspectPass";
    Desc.StageId = "Debug";
    Desc.DisplayName = LOCTEXT("Pass_PinInspect", "引脚探针可视化");
    Desc.Category = LOCTEXT("Cat_Debug", "调试");
    Desc.BriefDescription = LOCTEXT("Pass_PinInspect_Brief", "将任意 Render Graph 输出引脚可视化到主视口（支持基础色/法线/金属度/粗糙度/线性深度/Hi-Z/阴影图集）。");
}

bool FPinInspectPass::Initialize(FDynamicRHI& RHI, EPixelFormat OutputFormat)
{
    NearestSampler = RHI.CreateSampler({ ESamplerFilter::Nearest, ESamplerAddressMode::ClampToEdge, 1.0f });

    auto& SCM = FShaderCompilerManager::Get();
    const auto VSOut = SCM.CompileShader({ "/Features/Debug/PinInspect/PinInspect.usf", "MainVS", EShaderFrequency::Vertex });
    const auto PSOut = SCM.CompileShader({ "/Features/Debug/PinInspect/PinInspect.usf", "MainPS", EShaderFrequency::Pixel });
    if (!VSOut.bSuccess || !PSOut.bSuccess)
    {
        return false;
    }

    auto VS = RHI.CreateShader(EShaderFrequency::Vertex, VSOut.SpirvBytes, "MainVS", "PinInspect_VS");
    auto PS = RHI.CreateShader(EShaderFrequency::Pixel, PSOut.SpirvBytes, "MainPS", "PinInspect_PS");

    FRHIGraphicsPipelineDesc PDesc;
    PDesc.VertexShader = VS;
    PDesc.PixelShader = PS;
    PDesc.ColorAttachmentFormats = { OutputFormat };
    PDesc.DepthAttachmentFormat = EPixelFormat::Unknown;
    PDesc.CullMode = ECullMode::None;
    PDesc.bDepthTestEnable = false;
    PDesc.bDepthWriteEnable = false;
    PDesc.DebugName = "PinInspectPSO";
    InspectPSO = RHI.CreateGraphicsPipelineState(PDesc);
    return InspectPSO != nullptr && NearestSampler != nullptr;
}

void FPinInspectPass::Shutdown()
{
    InspectPSO.reset();
    NearestSampler.reset();
}

void FPinInspectPass::AddToRDG(
    FRDGBuilder& Builder,
    FRDGTextureHandle SourceTex,
    FRDGTextureHandle OutputTarget,
    const FSceneView& View,
    EPinInspectMode Mode,
    float Exposure)
{
    TArray<FRDGTextureUsage> Reads  = { { SourceTex, ERHIAccess::SRVGraphics } };
    TArray<FRDGTextureUsage> Writes = { { OutputTarget, ERHIAccess::RTV } };

    Builder.AddPass("PinInspectPass", Reads, Writes,
        [this, SourceTex, OutputTarget, View, Mode, Exposure](FRDGPassExecuteContext& Ctx)
    {
        if (!InspectPSO || !NearestSampler) return;
        auto Src = Ctx.GetTexture(SourceTex);
        auto Out = Ctx.GetTexture(OutputTarget);
        if (!Src || !Out) return;

        FRHIRenderingInfo Info;
        Info.RenderArea = View.ViewportSize;
        Info.ColorAttachments = {
            { Out, ELoadOp::Clear, EStoreOp::Store, FLinearColor(0, 0, 0, 1) }
        };

        FPinInspectPC PC{};
        PC.TexIdx      = Src->GetBindlessIndex();
        PC.SamplerIdx  = NearestSampler->GetBindlessIndex();
        PC.InspectMode = static_cast<uint32>(Mode);
        PC.NearZ       = View.NearZ;
        PC.Exposure    = Exposure;

        auto& Cmd = Ctx.RHICmdList;
        Cmd.BeginRendering(Info);
        Cmd.SetViewport(0, 0, static_cast<float>(View.ViewportSize.X), static_cast<float>(View.ViewportSize.Y));
        Cmd.SetScissor(0, 0, static_cast<uint32>(View.ViewportSize.X), static_cast<uint32>(View.ViewportSize.Y));
        Cmd.SetGraphicsPipeline(InspectPSO);
        Cmd.SetPushConstants(&PC, sizeof(PC));
        Cmd.Draw(3);
        Cmd.EndRendering();
    });
}
