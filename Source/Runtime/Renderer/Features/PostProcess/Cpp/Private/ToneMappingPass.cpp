#include "ToneMappingPass.h"
#include "DynamicRHI.h"
#include "ShaderCompiler.h"

namespace
{
    struct FBloomPC
    {
        uint32 SrcTexIdx;
        uint32 DstUavIdx;
        uint32 SamplerIdx;
        uint32 DstWidth;
        uint32 DstHeight;
        float Threshold;
        float Pad0;
        float Pad1;
    };

    struct FToneMapPC
    {
        uint32 HDRTexIdx;
        uint32 BloomTexIdx;
        uint32 SamplerIdx;
        float Exposure;
        float BloomIntensity;
        uint32 bUseBloom;
        uint32 Pad0;
        uint32 Pad1;
    };
}

FToneMappingPass::FToneMappingPass()
{
    Desc.TypeName = "ToneMappingPass";
    Desc.StageId = "PostProcess";
    Desc.DisplayName = LOCTEXT("Pass_ToneMap", "后处理链: HDR Bloom + ACES 色调映射");
    Desc.Category = LOCTEXT("Cat_PostProcess", "后处理");
    Desc.BriefDescription = LOCTEXT("Pass_ToneMap_Brief",
        "对线性 HDR 画面执行 1/4 分辨率阈值高亮提取与可分离 9-tap 高斯 Bloom 泛光，再经 ACES Filmic 色调映射输出至最终画面。");
    Desc.Inputs = {
        { "SceneColorHDR", LOCTEXT("Pin_HDR", "高动态光照颜色 (HDR)"), LOCTEXT("Pin_HDR_D", ""), EPassPinDirection::Input, EPassResourceKind::Texture2D, EPixelFormat::R16G16B16A16_SFLOAT }
    };
    Desc.Outputs = {
        { "FinalLDR", LOCTEXT("Pin_Final", "最终画面"), LOCTEXT("Pin_Final_D", ""), EPassPinDirection::Output, EPassResourceKind::Texture2D, EPixelFormat::B8G8R8A8_SRGB }
    };
}

FPassMemoryFootprint FToneMappingPass::GetMemoryFootprint(const FIntPoint& ViewportSize) const
{
    const uint64 BW = static_cast<uint64>(std::max(1, ViewportSize.X / 4));
    const uint64 BH = static_cast<uint64>(std::max(1, ViewportSize.Y / 4));
    FPassMemoryFootprint FP;
    FP.GpuTransientEstBytes = bEnableBloom ? (BW * BH * 8ull * 2ull) : 0ull;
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
    const auto ExtOut  = SCM.CompileShader({ "/Features/PostProcess/Bloom.usf", "BloomExtractCS", EShaderFrequency::Compute });
    const auto BlurHOut= SCM.CompileShader({ "/Features/PostProcess/Bloom.usf", "BloomBlurHCS", EShaderFrequency::Compute });
    const auto BlurVOut= SCM.CompileShader({ "/Features/PostProcess/Bloom.usf", "BloomBlurVCS", EShaderFrequency::Compute });
    if (!VSOut.bSuccess || !PSOut.bSuccess || !ExtOut.bSuccess || !BlurHOut.bSuccess || !BlurVOut.bSuccess)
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

    BloomExtractPSO = RHI.CreateComputePipelineState(
        RHI.CreateShader(EShaderFrequency::Compute, ExtOut.SpirvBytes, "BloomExtractCS", "BloomExtract_CS"), "BloomExtract_PSO");
    BloomBlurHPSO = RHI.CreateComputePipelineState(
        RHI.CreateShader(EShaderFrequency::Compute, BlurHOut.SpirvBytes, "BloomBlurHCS", "BloomBlurH_CS"), "BloomBlurH_PSO");
    BloomBlurVPSO = RHI.CreateComputePipelineState(
        RHI.CreateShader(EShaderFrequency::Compute, BlurVOut.SpirvBytes, "BloomBlurVCS", "BloomBlurV_CS"), "BloomBlurV_PSO");

    return ToneMapPSO && BloomExtractPSO && BloomBlurHPSO && BloomBlurVPSO && LinearSampler;
}

void FToneMappingPass::Shutdown()
{
    BloomBlurVPSO.reset();
    BloomBlurHPSO.reset();
    BloomExtractPSO.reset();
    ToneMapPSO.reset();
    LinearSampler.reset();
}

void FToneMappingPass::AddToRDG(FRDGBuilder& Builder, FRDGTextureHandle SceneColorHDR, FRDGTextureHandle OutputTarget, const FSceneView& View)
{
    const bool bRunBloom = bEnableBloom && BloomIntensity > 0.001f && BloomExtractPSO && BloomBlurHPSO && BloomBlurVPSO;
    FRDGTextureHandle BloomA;
    FRDGTextureHandle BloomB;

    if (bRunBloom)
    {
        const uint32 BW = static_cast<uint32>(std::max(1, View.ViewportSize.X / 4));
        const uint32 BH = static_cast<uint32>(std::max(1, View.ViewportSize.Y / 4));
        const ETextureUsageFlags BFlags = ETextureUsageFlags::Storage | ETextureUsageFlags::Sampled;
        BloomA = Builder.CreateTexture("Bloom_HalfA", { BW, BH, 1, 1, EPixelFormat::R16G16B16A16_SFLOAT, BFlags });
        BloomB = Builder.CreateTexture("Bloom_HalfB", { BW, BH, 1, 1, EPixelFormat::R16G16B16A16_SFLOAT, BFlags });

        Builder.AddPass("Bloom_Extract",
            { { SceneColorHDR, ERHIAccess::SRVCompute } },
            { { BloomA, ERHIAccess::UAVCompute } },
            [this, SceneColorHDR, BloomA, BW, BH](FRDGPassExecuteContext& Ctx)
        {
            auto& Cmd = Ctx.RHICmdList;
            Cmd.SetComputePipeline(BloomExtractPSO);
            FBloomPC PC{ Ctx.GetTexture(SceneColorHDR)->GetBindlessIndex(), Ctx.GetTexture(BloomA)->GetBindlessUAVIndex(),
                         LinearSampler->GetBindlessIndex(), BW, BH, BloomThreshold, 0.0f, 0.0f };
            Cmd.SetPushConstants(&PC, sizeof(PC));
            Cmd.Dispatch((BW + 7u) / 8u, (BH + 7u) / 8u, 1u);
        });

        Builder.AddPass("Bloom_BlurH",
            { { BloomA, ERHIAccess::SRVCompute } },
            { { BloomB, ERHIAccess::UAVCompute } },
            [this, BloomA, BloomB, BW, BH](FRDGPassExecuteContext& Ctx)
        {
            auto& Cmd = Ctx.RHICmdList;
            Cmd.SetComputePipeline(BloomBlurHPSO);
            FBloomPC PC{ Ctx.GetTexture(BloomA)->GetBindlessIndex(), Ctx.GetTexture(BloomB)->GetBindlessUAVIndex(),
                         LinearSampler->GetBindlessIndex(), BW, BH, 0.0f, 0.0f, 0.0f };
            Cmd.SetPushConstants(&PC, sizeof(PC));
            Cmd.Dispatch((BW + 7u) / 8u, (BH + 7u) / 8u, 1u);
        });

        Builder.AddPass("Bloom_BlurV",
            { { BloomB, ERHIAccess::SRVCompute } },
            { { BloomA, ERHIAccess::UAVCompute } },
            [this, BloomB, BloomA, BW, BH](FRDGPassExecuteContext& Ctx)
        {
            auto& Cmd = Ctx.RHICmdList;
            Cmd.SetComputePipeline(BloomBlurVPSO);
            FBloomPC PC{ Ctx.GetTexture(BloomB)->GetBindlessIndex(), Ctx.GetTexture(BloomA)->GetBindlessUAVIndex(),
                         LinearSampler->GetBindlessIndex(), BW, BH, 0.0f, 0.0f, 0.0f };
            Cmd.SetPushConstants(&PC, sizeof(PC));
            Cmd.Dispatch((BW + 7u) / 8u, (BH + 7u) / 8u, 1u);
        });
    }

    TArray<FRDGTextureUsage> Reads = { { SceneColorHDR, ERHIAccess::SRVGraphics } };
    if (bRunBloom) Reads.push_back({ BloomA, ERHIAccess::SRVGraphics });
    TArray<FRDGTextureUsage> Writes = { { OutputTarget, ERHIAccess::RTV } };

    Builder.AddPass("ToneMappingPass", Reads, Writes, [this, SceneColorHDR, BloomA, OutputTarget, View, bRunBloom](FRDGPassExecuteContext& Ctx)
    {
        if (!ToneMapPSO || !LinearSampler) return;
        auto HDRTex = Ctx.GetTexture(SceneColorHDR);
        auto OutTex = Ctx.GetTexture(OutputTarget);
        const uint32 HDRIdx = HDRTex->GetBindlessIndex();
        const uint32 BloomIdx = bRunBloom ? Ctx.GetTexture(BloomA)->GetBindlessIndex() : HDRIdx;

        FRHIRenderingInfo Info;
        Info.RenderArea = View.ViewportSize;
        Info.ColorAttachments = {
            { OutTex, ELoadOp::Clear, EStoreOp::Store, FLinearColor(0, 0, 0, 1) }
        };

        FToneMapPC PC{ HDRIdx, BloomIdx, LinearSampler->GetBindlessIndex(), Exposure, BloomIntensity, bRunBloom ? 1u : 0u, 0u, 0u };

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
