#include "ToneMappingPass.h"
#include "DynamicRHI.h"
#include "ShaderCompiler.h"

namespace
{
    struct FToneMapPC
    {
        uint32 HDRTexIdx;
        uint32 BloomTexIdx;
        uint32 SamplerIdx;
        float Exposure;
        float BloomIntensity;
        uint32 bUseBloom;
        uint32 ExposureStateBufIdx;
        uint32 bUseAutoExposure;
    };
    static_assert(sizeof(FToneMapPC) == 32, "FToneMapPC must be 32 bytes");
}

FToneMappingPass::FToneMappingPass()
{
    Desc.TypeName = "ToneMappingPass";
    Desc.StageId = "PostProcess";
    Desc.DisplayName = LOCTEXT("Pass_ToneMap", "色调映射: 泛光/曝光合成 + ACES Filmic");
    Desc.Category = LOCTEXT("Cat_PostProcess", "后处理");
    Desc.BriefDescription = LOCTEXT("Pass_ToneMap_Brief",
        "汇总线性 HDR、可选 SPD BloomHDR 与可选 EyeAdaptation 自动曝光状态缓冲，经 ACES Filmic（Slang 首选 / HLSL 回退）色调映射输出最终画面。若独立 SPDBloom 阶段关闭，可由调用方回退内置 5 级泛光。");
    Desc.Inputs = {
        { "SceneColorHDR",       LOCTEXT("Pin_HDR", "高动态光照颜色 (HDR)"),       LOCTEXT("Pin_HDR_D", ""), EPassPinDirection::Input, EPassResourceKind::Texture2D, EPixelFormat::R16G16B16A16_SFLOAT },
        { "BloomHDR",            LOCTEXT("Pin_BloomHDR", "泛光图 (BloomHDR)"),     LOCTEXT("Pin_BloomHDR_D", "可选 SPD 泛光输入"), EPassPinDirection::Input, EPassResourceKind::Texture2D, EPixelFormat::R16G16B16A16_SFLOAT, 0.5f, true },
        { "ExposureStateBuffer", LOCTEXT("Pin_ExpState", "自动曝光状态缓冲"),       LOCTEXT("Pin_ExpState_D", "可选 EyeAdaptation 输出"), EPassPinDirection::Input, EPassResourceKind::Buffer, EPixelFormat::Unknown, 1.0f, true }
    };
    Desc.Outputs = {
        { "FinalLDR", LOCTEXT("Pin_Final", "最终画面"), LOCTEXT("Pin_Final_D", ""), EPassPinDirection::Output, EPassResourceKind::Texture2D, EPixelFormat::B8G8R8A8_SRGB }
    };
}

FPassMemoryFootprint FToneMappingPass::GetMemoryFootprint(const FIntPoint& /*ViewportSize*/) const
{
    FPassMemoryFootprint FP{};
    FP.GpuTransientEstBytes = 0ull;
    return FP;
}

bool FToneMappingPass::Initialize(FDynamicRHI& RHI, EPixelFormat OutputFormat)
{
    LinearSampler = RHI.CreateSampler({ ESamplerFilter::Linear, ESamplerAddressMode::ClampToEdge, 1.0f });

    auto& SCM = FShaderCompilerManager::Get();
    // Prefer Slang backend when available (M16-3), falling back seamlessly to HLSL DXC.
    FShaderCompileOutput VSOut = SCM.CompileShader({ "/Features/PostProcess/ToneMappingACES.slang", "MainVS", EShaderFrequency::Vertex });
    FShaderCompileOutput PSOut = SCM.CompileShader({ "/Features/PostProcess/ToneMappingACES.slang", "MainPS", EShaderFrequency::Pixel });
    if (!VSOut.bSuccess || !PSOut.bSuccess)
    {
        VSOut = SCM.CompileShader({ "/Features/PostProcess/ToneMappingACES.usf", "MainVS", EShaderFrequency::Vertex });
        PSOut = SCM.CompileShader({ "/Features/PostProcess/ToneMappingACES.usf", "MainPS", EShaderFrequency::Pixel });
    }
    if (!VSOut.bSuccess || !PSOut.bSuccess)
    {
        return false;
    }

    auto VS = RHI.CreateShader(EShaderFrequency::Vertex, VSOut.SpirvBytes, "MainVS", "ToneMap_VS");
    auto PS = RHI.CreateShader(EShaderFrequency::Pixel,  PSOut.SpirvBytes, "MainPS", "ToneMap_PS");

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

    return ToneMapPSO && LinearSampler;
}

void FToneMappingPass::Shutdown()
{
    ToneMapPSO.reset();
    LinearSampler.reset();
}

void FToneMappingPass::AddToRDG(
    FRDGBuilder& Builder,
    FRDGTextureHandle SceneColorHDR,
    FRDGTextureHandle OutputTarget,
    const FSceneView& View,
    FRDGTextureHandle ExternalBloomHDR,
    FRDGBufferHandle ExposureStateBuffer,
    bool /*bExternalBloomControlled*/,
    float ExternalBloomIntensity)
{
    const float EffectiveBloomIntensity = (ExternalBloomIntensity >= 0.0f) ? ExternalBloomIntensity : BloomIntensity;
    const FRDGTextureHandle FinalBloom = ExternalBloomHDR;
    const bool bUseBloom = bEnableBloom && FinalBloom.IsValid() && EffectiveBloomIntensity > 0.001f;

    TArray<FRDGTextureUsage> Reads = { { SceneColorHDR, ERHIAccess::SRVGraphics } };
    if (bUseBloom) Reads.push_back({ FinalBloom, ERHIAccess::SRVGraphics });
    TArray<FRDGTextureUsage> Writes = { { OutputTarget, ERHIAccess::RTV } };
    TArray<FRDGBufferUsage> BufReads;
    const bool bUseAutoExposure = ExposureStateBuffer.IsValid();
    if (bUseAutoExposure) BufReads.push_back({ ExposureStateBuffer, ERHIAccess::SRVGraphics });

    Builder.AddPass("ToneMappingPass", Reads, Writes, BufReads, {},
        [this, SceneColorHDR, FinalBloom, OutputTarget, ExposureStateBuffer, View, bUseBloom, bUseAutoExposure, EffectiveBloomIntensity](FRDGPassExecuteContext& Ctx)
    {
        if (!ToneMapPSO || !LinearSampler) return;
        auto HDRTex = Ctx.GetTexture(SceneColorHDR);
        auto OutTex = Ctx.GetTexture(OutputTarget);
        const uint32 HDRIdx = HDRTex->GetBindlessIndex();
        const uint32 BloomIdx = bUseBloom ? Ctx.GetTexture(FinalBloom)->GetBindlessIndex() : HDRIdx;
        const uint32 ExpBufIdx = bUseAutoExposure ? Ctx.GetBuffer(ExposureStateBuffer)->GetBindlessIndex() : 0u;

        FRHIRenderingInfo Info;
        Info.RenderArea = View.ViewportSize;
        Info.ColorAttachments = {
            { OutTex, ELoadOp::Clear, EStoreOp::Store, FLinearColor(0, 0, 0, 1) }
        };

        FToneMapPC PC{ HDRIdx, BloomIdx, LinearSampler->GetBindlessIndex(), Exposure, EffectiveBloomIntensity, bUseBloom ? 1u : 0u, ExpBufIdx, bUseAutoExposure ? 1u : 0u };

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
