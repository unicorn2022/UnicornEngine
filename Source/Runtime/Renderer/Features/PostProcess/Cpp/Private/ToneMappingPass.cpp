#include "ToneMappingPass.h"
#include "DynamicRHI.h"
#include "ShaderCompiler.h"

namespace
{
    struct FBloomPC
    {
        uint32 SrcTexIdx;
        uint32 PrevMipTexIdx;
        uint32 DstUavIdx;
        uint32 SamplerIdx;
        uint32 DstWidth;
        uint32 DstHeight;
        float Threshold;
        float FilterRadius;
    };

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
    const auto ExtOut  = SCM.CompileShader({ "/Features/PostProcess/Bloom.usf", "BloomExtractCS",    EShaderFrequency::Compute });
    const auto DownOut = SCM.CompileShader({ "/Features/PostProcess/Bloom.usf", "BloomDownsampleCS", EShaderFrequency::Compute });
    const auto UpOut   = SCM.CompileShader({ "/Features/PostProcess/Bloom.usf", "BloomUpsampleCS",   EShaderFrequency::Compute });
    if (!VSOut.bSuccess || !PSOut.bSuccess || !ExtOut.bSuccess || !DownOut.bSuccess || !UpOut.bSuccess)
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
    BloomDownsamplePSO = RHI.CreateComputePipelineState(
        RHI.CreateShader(EShaderFrequency::Compute, DownOut.SpirvBytes, "BloomDownsampleCS", "BloomDownsample_CS"), "BloomDownsample_PSO");
    BloomUpsamplePSO = RHI.CreateComputePipelineState(
        RHI.CreateShader(EShaderFrequency::Compute, UpOut.SpirvBytes, "BloomUpsampleCS", "BloomUpsample_CS"), "BloomUpsample_PSO");

    return ToneMapPSO && BloomExtractPSO && BloomDownsamplePSO && BloomUpsamplePSO && LinearSampler;
}

void FToneMappingPass::Shutdown()
{
    BloomUpsamplePSO.reset();
    BloomDownsamplePSO.reset();
    BloomExtractPSO.reset();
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
    bool bExternalBloomControlled,
    float ExternalBloomIntensity)
{
    const float EffectiveBloomIntensity = (ExternalBloomIntensity >= 0.0f) ? ExternalBloomIntensity : BloomIntensity;
    const bool bRunLegacyBloom = !bExternalBloomControlled &&
        bEnableBloom && BloomIntensity > 0.001f && BloomExtractPSO && BloomDownsamplePSO && BloomUpsamplePSO;
    static constexpr uint32 NumBloomMips = 5;
    FRDGTextureHandle FinalBloom = ExternalBloomHDR;
    bool bUseBloom = bExternalBloomControlled
        ? (ExternalBloomHDR.IsValid() && EffectiveBloomIntensity > 0.001f)
        : false;

    if (bRunLegacyBloom)
    {
        const ETextureUsageFlags BFlags = ETextureUsageFlags::Storage | ETextureUsageFlags::Sampled;
        uint32 MW[NumBloomMips]{};
        uint32 MH[NumBloomMips]{};
        FRDGTextureHandle DownMips[NumBloomMips]{};
        FRDGTextureHandle UpMips[NumBloomMips]{};

        uint32 CurW = static_cast<uint32>(std::max(1, View.ViewportSize.X));
        uint32 CurH = static_cast<uint32>(std::max(1, View.ViewportSize.Y));
        for (uint32 m = 0; m < NumBloomMips; ++m)
        {
            CurW = std::max(1u, CurW / 2u);
            CurH = std::max(1u, CurH / 2u);
            MW[m] = CurW;
            MH[m] = CurH;
            DownMips[m] = Builder.CreateTexture(
                FString("Bloom_Mip") + std::to_string(m),
                { MW[m], MH[m], 1, 1, EPixelFormat::R16G16B16A16_SFLOAT, BFlags });
        }
        for (uint32 m = 0; m < NumBloomMips - 1; ++m)
        {
            UpMips[m] = Builder.CreateTexture(
                FString("Bloom_Up") + std::to_string(m),
                { MW[m], MH[m], 1, 1, EPixelFormat::R16G16B16A16_SFLOAT, BFlags });
        }

        // Extract Mip 0 (1/2 res) with Karis average
        Builder.AddPass("Bloom_Extract",
            { { SceneColorHDR, ERHIAccess::SRVCompute } },
            { { DownMips[0], ERHIAccess::UAVCompute } },
            [this, SceneColorHDR, Dst = DownMips[0], W = MW[0], H = MH[0]](FRDGPassExecuteContext& Ctx)
        {
            auto& Cmd = Ctx.RHICmdList;
            Cmd.SetComputePipeline(BloomExtractPSO);
            const uint32 SrcIdx = Ctx.GetTexture(SceneColorHDR)->GetBindlessIndex();
            FBloomPC PC{ SrcIdx, SrcIdx, Ctx.GetTexture(Dst)->GetBindlessUAVIndex(),
                         LinearSampler->GetBindlessIndex(), W, H, BloomThreshold, 1.0f };
            Cmd.SetPushConstants(&PC, sizeof(PC));
            Cmd.Dispatch((W + 7u) / 8u, (H + 7u) / 8u, 1u);
        });

        // Progressive 13-tap Jimenez downsample: Mip 0 -> 1 -> 2 -> 3 -> 4
        for (uint32 m = 1; m < NumBloomMips; ++m)
        {
            const FString PassName = FString("Bloom_Downsample_") + std::to_string(m);
            Builder.AddPass(PassName.c_str(),
                { { DownMips[m - 1], ERHIAccess::SRVCompute } },
                { { DownMips[m], ERHIAccess::UAVCompute } },
                [this, Src = DownMips[m - 1], Dst = DownMips[m], W = MW[m], H = MH[m]](FRDGPassExecuteContext& Ctx)
            {
                auto& Cmd = Ctx.RHICmdList;
                Cmd.SetComputePipeline(BloomDownsamplePSO);
                const uint32 SrcIdx = Ctx.GetTexture(Src)->GetBindlessIndex();
                FBloomPC PC{ SrcIdx, SrcIdx, Ctx.GetTexture(Dst)->GetBindlessUAVIndex(),
                             LinearSampler->GetBindlessIndex(), W, H, 0.0f, 1.0f };
                Cmd.SetPushConstants(&PC, sizeof(PC));
                Cmd.Dispatch((W + 7u) / 8u, (H + 7u) / 8u, 1u);
            });
        }

        // Progressive circular 3x3 Tent upsample: Mip 4 -> Up3 -> Up2 -> Up1 -> Up0
        FRDGTextureHandle LowTex = DownMips[NumBloomMips - 1];
        for (int32 m = static_cast<int32>(NumBloomMips) - 2; m >= 0; --m)
        {
            const FString PassName = FString("Bloom_Upsample_") + std::to_string(m);
            FRDGTextureHandle CurrMip = DownMips[m];
            FRDGTextureHandle DstUp = UpMips[m];
            Builder.AddPass(PassName.c_str(),
                { { LowTex, ERHIAccess::SRVCompute }, { CurrMip, ERHIAccess::SRVCompute } },
                { { DstUp, ERHIAccess::UAVCompute } },
                [this, LowTex, CurrMip, DstUp, W = MW[m], H = MH[m]](FRDGPassExecuteContext& Ctx)
            {
                auto& Cmd = Ctx.RHICmdList;
                Cmd.SetComputePipeline(BloomUpsamplePSO);
                FBloomPC PC{ Ctx.GetTexture(LowTex)->GetBindlessIndex(),
                             Ctx.GetTexture(CurrMip)->GetBindlessIndex(),
                             Ctx.GetTexture(DstUp)->GetBindlessUAVIndex(),
                             LinearSampler->GetBindlessIndex(), W, H, 0.0f, 1.0f };
                Cmd.SetPushConstants(&PC, sizeof(PC));
                Cmd.Dispatch((W + 7u) / 8u, (H + 7u) / 8u, 1u);
            });
            LowTex = DstUp;
        }
        FinalBloom = UpMips[0];
        bUseBloom = true;
    }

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
