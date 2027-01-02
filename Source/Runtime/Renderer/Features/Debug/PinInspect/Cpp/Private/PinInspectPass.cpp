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
        uint32 ChannelMask;
        float Pad1;
        float Pad2;
    };
    static_assert(sizeof(FPinInspectPC) == 32, "FPinInspectPC must be 32 bytes");

    bool IsUintInspectMode(EPinInspectMode Mode)
    {
        return Mode == EPinInspectMode::UintHash ||
               Mode == EPinInspectMode::UintClusterID ||
               Mode == EPinInspectMode::UintPrimID ||
               Mode == EPinInspectMode::UintMaterialDepth;
    }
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

    PDesc.ColorAttachmentFormats = { EPixelFormat::R8G8B8A8_UNORM };
    PDesc.DebugName = "PinInspectPreviewPSO";
    PreviewPSO = RHI.CreateGraphicsPipelineState(PDesc);

    PDesc.ColorAttachmentFormats = { EPixelFormat::R32G32B32A32_SFLOAT };
    PDesc.DebugName = "PinInspectRawDumpPSO";
    RawDumpPSO = RHI.CreateGraphicsPipelineState(PDesc);

    const auto UintPSOut = SCM.CompileShader({ "/Features/Debug/PinInspect/PinInspectUint.usf", "MainPS", EShaderFrequency::Pixel });
    if (UintPSOut.bSuccess)
    {
        auto UintPS = RHI.CreateShader(EShaderFrequency::Pixel, UintPSOut.SpirvBytes, "MainPS", "PinInspectUint_PS");
        FRHIGraphicsPipelineDesc UPDesc = PDesc;
        UPDesc.PixelShader = UintPS;
        UPDesc.ColorAttachmentFormats = { OutputFormat };
        UPDesc.DebugName = "PinInspectUintPSO";
        InspectUintPSO = RHI.CreateGraphicsPipelineState(UPDesc);

        UPDesc.ColorAttachmentFormats = { EPixelFormat::R8G8B8A8_UNORM };
        UPDesc.DebugName = "PinInspectPreviewUintPSO";
        PreviewUintPSO = RHI.CreateGraphicsPipelineState(UPDesc);

        UPDesc.ColorAttachmentFormats = { EPixelFormat::R32G32B32A32_SFLOAT };
        UPDesc.DebugName = "PinInspectRawDumpUintPSO";
        RawDumpUintPSO = RHI.CreateGraphicsPipelineState(UPDesc);
    }
    return InspectPSO != nullptr && PreviewPSO != nullptr && NearestSampler != nullptr;
}

void FPinInspectPass::Shutdown()
{
    RawDumpUintPSO.reset();
    RawDumpPSO.reset();
    PreviewUintPSO.reset();
    PreviewPSO.reset();
    InspectUintPSO.reset();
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
        PC.ChannelMask = 0xFu;

        auto& Cmd = Ctx.RHICmdList;
        Cmd.BeginRendering(Info);
        Cmd.SetViewport(0, 0, static_cast<float>(View.ViewportSize.X), static_cast<float>(View.ViewportSize.Y));
        Cmd.SetScissor(0, 0, static_cast<uint32>(View.ViewportSize.X), static_cast<uint32>(View.ViewportSize.Y));
        Cmd.SetGraphicsPipeline((IsUintInspectMode(Mode) && InspectUintPSO) ? InspectUintPSO : InspectPSO);
        Cmd.SetPushConstants(&PC, sizeof(PC));
        Cmd.Draw(3);
        Cmd.EndRendering();
    });
}

void FPinInspectPass::RecordPreviewDraw(
    FRHICommandList& Cmd,
    const FRHITextureRef& SrcTex,
    const FRHITextureRef& DstPreviewTex,
    const FIntPoint& DstSize,
    EPinInspectMode Mode,
    float NearZ,
    float Exposure,
    uint32 ChannelMask) const
{
    const bool bUint = IsUintInspectMode(Mode);
    const FRHIGraphicsPipelineStateRef& PSO = (bUint && PreviewUintPSO) ? PreviewUintPSO : PreviewPSO;
    if (!PSO || !NearestSampler || !SrcTex || !DstPreviewTex || DstSize.X <= 0 || DstSize.Y <= 0)
    {
        return;
    }

    FRHIRenderingInfo Info;
    Info.RenderArea = DstSize;
    Info.ColorAttachments = {
        { DstPreviewTex, ELoadOp::Clear, EStoreOp::Store, FLinearColor(0, 0, 0, 1) }
    };

    FPinInspectPC PC{};
    PC.TexIdx      = SrcTex->GetBindlessIndex();
    PC.SamplerIdx  = NearestSampler->GetBindlessIndex();
    PC.InspectMode = static_cast<uint32>(Mode);
    PC.NearZ       = NearZ;
    PC.Exposure    = Exposure;
    PC.ChannelMask = ChannelMask;

    Cmd.BeginRendering(Info);
    Cmd.SetViewport(0, 0, static_cast<float>(DstSize.X), static_cast<float>(DstSize.Y));
    Cmd.SetScissor(0, 0, static_cast<uint32>(DstSize.X), static_cast<uint32>(DstSize.Y));
    Cmd.SetGraphicsPipeline(PSO);
    Cmd.SetPushConstants(&PC, sizeof(PC));
    Cmd.Draw(3);
    Cmd.EndRendering();
}

void FPinInspectPass::RecordRawDumpDraw(
    FRHICommandList& Cmd,
    const FRHITextureRef& SrcTex,
    const FRHITextureRef& DstFloatTex,
    const FIntPoint& DstSize,
    bool bIsUintSrc) const
{
    const FRHIGraphicsPipelineStateRef& PSO = bIsUintSrc ? RawDumpUintPSO : RawDumpPSO;
    if (!PSO || !NearestSampler || !SrcTex || !DstFloatTex || DstSize.X <= 0 || DstSize.Y <= 0)
    {
        return;
    }

    FRHIRenderingInfo Info;
    Info.RenderArea = DstSize;
    Info.ColorAttachments = {
        { DstFloatTex, ELoadOp::Clear, EStoreOp::Store, FLinearColor(0, 0, 0, 0) }
    };

    FPinInspectPC PC{};
    PC.TexIdx      = SrcTex->GetBindlessIndex();
    PC.SamplerIdx  = NearestSampler->GetBindlessIndex();
    PC.InspectMode = static_cast<uint32>(EPinInspectMode::RawFloatDump);
    PC.NearZ       = 10.0f;
    PC.Exposure    = 1.0f;
    PC.ChannelMask = 0xFu;

    Cmd.BeginRendering(Info);
    Cmd.SetViewport(0, 0, static_cast<float>(DstSize.X), static_cast<float>(DstSize.Y));
    Cmd.SetScissor(0, 0, static_cast<uint32>(DstSize.X), static_cast<uint32>(DstSize.Y));
    Cmd.SetGraphicsPipeline(PSO);
    Cmd.SetPushConstants(&PC, sizeof(PC));
    Cmd.Draw(3);
    Cmd.EndRendering();
}
