#include "SPDBloomPass.h"
#include "DynamicRHI.h"
#include "ShaderCompiler.h"

namespace
{
    struct FBloomSPDPC
    {
        uint32 SrcHDRTexIdx;
        uint32 Mip0UavIdx;
        uint32 Mip1UavIdx;
        uint32 Mip2UavIdx;
        uint32 Mip3UavIdx;
        uint32 LinearSamplerIdx;
        uint32 Mip0Width;
        uint32 Mip0Height;
        float BloomThreshold;
        float SoftKnee;
        uint32 ExposureStateBufIdx;
        float ManualExposure;
    };
    static_assert(sizeof(FBloomSPDPC) == 48, "FBloomSPDPC must be 48 bytes");

    struct FBloomUpsamplePC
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
    static_assert(sizeof(FBloomUpsamplePC) == 32, "FBloomUpsamplePC must be 32 bytes");
}

FSPDBloomPass::FSPDBloomPass()
{
    Desc.TypeName = "SPDBloomPass";
    Desc.StageId = "SPDBloom";
    Desc.DisplayName = LOCTEXT("Pass_SPDBloom", "单遍 SPD 泛光: Karis 4 级下采样 + Tent 上采样");
    Desc.Category = LOCTEXT("Cat_PostProcess", "后处理");
    Desc.BriefDescription = LOCTEXT("Pass_SPDBloom_Brief",
        "使用 SinglePassBloomSPD.usf 在单次 Compute Dispatch 内借助 groupshared 完成 Karis 加权阈值提取与 Mip0-Mip3 四级下采样，再以 3x3 圆形 Tent 滤波器渐进上采样输出 BloomHDR。");
    Desc.Inputs = {
        { "SceneHDR", LOCTEXT("Pin_HDR", "高动态光照颜色 (HDR)"), LOCTEXT("Pin_HDR_D", "待提取泛光的线性 HDR"), EPassPinDirection::Input, EPassResourceKind::Texture2D, EPixelFormat::R16G16B16A16_SFLOAT }
    };
    Desc.Outputs = {
        { "BloomHDR", LOCTEXT("Pin_BloomHDR", "泛光图 (BloomHDR)"), LOCTEXT("Pin_BloomHDR_D", "1/2 分辨率 Karis 能量守恒泛光输出"), EPassPinDirection::Output, EPassResourceKind::Texture2D, EPixelFormat::R16G16B16A16_SFLOAT, 0.5f }
    };
}

FPassMemoryFootprint FSPDBloomPass::GetMemoryFootprint(const FIntPoint& ViewportSize) const
{
    const uint64 BW = static_cast<uint64>(std::max(1, ViewportSize.X / 2));
    const uint64 BH = static_cast<uint64>(std::max(1, ViewportSize.Y / 2));
    FPassMemoryFootprint FP{};
    // Down Mip0..3 + Up Mip2..0 transient RGBA16F footprint estimate
    FP.GpuTransientEstBytes = static_cast<uint64>(static_cast<double>(BW * BH * 8ull) * 1.65);
    return FP;
}

bool FSPDBloomPass::Initialize(FDynamicRHI& RHI)
{
    LinearSampler = RHI.CreateSampler({ ESamplerFilter::Linear, ESamplerAddressMode::ClampToEdge, 1.0f });

    auto& SCM = FShaderCompilerManager::Get();
    const auto SpdOut  = SCM.CompileShader({ "/Features/PostProcess/SinglePassBloomSPD.usf", "SinglePassBloomDownsampleCS", EShaderFrequency::Compute });
    const auto DownOut = SCM.CompileShader({ "/Features/PostProcess/Bloom.usf", "BloomDownsampleCS", EShaderFrequency::Compute });
    const auto UpOut   = SCM.CompileShader({ "/Features/PostProcess/Bloom.usf", "BloomUpsampleCS", EShaderFrequency::Compute });
    if (!SpdOut.bSuccess || !DownOut.bSuccess || !UpOut.bSuccess)
    {
        return false;
    }

    SPDDownsamplePSO = RHI.CreateComputePipelineState(
        RHI.CreateShader(EShaderFrequency::Compute, SpdOut.SpirvBytes, "SinglePassBloomDownsampleCS", "SPDBloom_DownsampleCS"),
        "SPDBloom_DownsamplePSO");
    BloomDownsamplePSO = RHI.CreateComputePipelineState(
        RHI.CreateShader(EShaderFrequency::Compute, DownOut.SpirvBytes, "BloomDownsampleCS", "SPDBloom_Mip4DownCS"),
        "SPDBloom_Mip4DownPSO");
    BloomUpsamplePSO = RHI.CreateComputePipelineState(
        RHI.CreateShader(EShaderFrequency::Compute, UpOut.SpirvBytes, "BloomUpsampleCS", "SPDBloom_UpsampleCS"),
        "SPDBloom_UpsamplePSO");

    return LinearSampler && SPDDownsamplePSO && BloomDownsamplePSO && BloomUpsamplePSO;
}

void FSPDBloomPass::Shutdown()
{
    BloomUpsamplePSO.reset();
    BloomDownsamplePSO.reset();
    SPDDownsamplePSO.reset();
    LinearSampler.reset();
}

FRDGTextureHandle FSPDBloomPass::AddToRDG(
    FRDGBuilder& Builder,
    FRDGTextureHandle SceneHDR,
    const FSceneView& View,
    FRDGBufferHandle ExposureStateBuf,
    float ManualExposure)
{
    if (!SPDDownsamplePSO || !BloomDownsamplePSO || !BloomUpsamplePSO || !LinearSampler || !SceneHDR.IsValid() || BloomIntensity <= 0.001f)
    {
        return {};
    }

    const FRHITextureDesc SrcDesc = Builder.GetTextureDesc(SceneHDR);
    const uint32 InW = (SrcDesc.Width > 0u) ? SrcDesc.Width : static_cast<uint32>(std::max(1, View.ViewportSize.X));
    const uint32 InH = (SrcDesc.Height > 0u) ? SrcDesc.Height : static_cast<uint32>(std::max(1, View.ViewportSize.Y));

    static constexpr uint32 NumMips = 5u;
    uint32 MW[NumMips]{};
    uint32 MH[NumMips]{};
    MW[0] = std::max(1u, (InW + 1u) / 2u);
    MH[0] = std::max(1u, (InH + 1u) / 2u);
    for (uint32 m = 1u; m < NumMips; ++m)
    {
        MW[m] = std::max(1u, (MW[m - 1u] + 1u) / 2u);
        MH[m] = std::max(1u, (MH[m - 1u] + 1u) / 2u);
    }

    const ETextureUsageFlags BFlags = ETextureUsageFlags::Storage | ETextureUsageFlags::Sampled;
    FRDGTextureHandle DownMips[NumMips]{};
    FRDGTextureHandle UpMips[NumMips - 1u]{};
    for (uint32 m = 0u; m < NumMips; ++m)
    {
        DownMips[m] = Builder.CreateTexture(
            FString("SPD_BloomMip") + std::to_string(m),
            { MW[m], MH[m], 1, 1, EPixelFormat::R16G16B16A16_SFLOAT, BFlags });
    }
    for (uint32 m = 0u; m < NumMips - 1u; ++m)
    {
        UpMips[m] = Builder.CreateTexture(
            FString("SPD_BloomUp") + std::to_string(m),
            { MW[m], MH[m], 1, 1, EPixelFormat::R16G16B16A16_SFLOAT, BFlags });
    }

    TArray<FRDGBufferUsage> SpdBufReads;
    if (ExposureStateBuf.IsValid())
    {
        SpdBufReads.push_back({ ExposureStateBuf, ERHIAccess::SRVCompute });
    }

    Builder.AddPass("SPDBloom_Downsample4Mips",
        { { SceneHDR, ERHIAccess::SRVCompute } },
        {
            { DownMips[0], ERHIAccess::UAVCompute },
            { DownMips[1], ERHIAccess::UAVCompute },
            { DownMips[2], ERHIAccess::UAVCompute },
            { DownMips[3], ERHIAccess::UAVCompute }
        },
        SpdBufReads, {},
        [this, SceneHDR, ExposureStateBuf, ManualExposure, Down0 = DownMips[0], Down1 = DownMips[1], Down2 = DownMips[2], Down3 = DownMips[3],
         M0W = MW[0], M0H = MH[0]](FRDGPassExecuteContext& Ctx)
    {
        auto& Cmd = Ctx.RHICmdList;
        Cmd.SetComputePipeline(SPDDownsamplePSO);
        FBloomSPDPC PC{};
        PC.SrcHDRTexIdx        = Ctx.GetTexture(SceneHDR)->GetBindlessIndex();
        PC.Mip0UavIdx          = Ctx.GetTexture(Down0)->GetBindlessUAVIndex();
        PC.Mip1UavIdx          = Ctx.GetTexture(Down1)->GetBindlessUAVIndex();
        PC.Mip2UavIdx          = Ctx.GetTexture(Down2)->GetBindlessUAVIndex();
        PC.Mip3UavIdx          = Ctx.GetTexture(Down3)->GetBindlessUAVIndex();
        PC.LinearSamplerIdx    = LinearSampler->GetBindlessIndex();
        PC.Mip0Width           = M0W;
        PC.Mip0Height          = M0H;
        PC.BloomThreshold      = BloomThreshold;
        PC.SoftKnee            = std::max(0.01f, SoftKnee);
        PC.ExposureStateBufIdx = ExposureStateBuf.IsValid() ? Ctx.GetBuffer(ExposureStateBuf)->GetBindlessIndex() : UINT32_MAX;
        PC.ManualExposure      = std::max(1e-4f, ManualExposure);
        Cmd.SetPushConstants(&PC, sizeof(PC));
        Cmd.Dispatch((M0W + 15u) / 16u, (M0H + 15u) / 16u, 1u);
    });

    Builder.AddPass("SPDBloom_DownsampleMip4",
        { { DownMips[3], ERHIAccess::SRVCompute } },
        { { DownMips[4], ERHIAccess::UAVCompute } },
        [this, Src = DownMips[3], Dst = DownMips[4], W = MW[4], H = MH[4]](FRDGPassExecuteContext& Ctx)
    {
        auto& Cmd = Ctx.RHICmdList;
        Cmd.SetComputePipeline(BloomDownsamplePSO);
        const uint32 SrcIdx = Ctx.GetTexture(Src)->GetBindlessIndex();
        FBloomUpsamplePC PC{};
        PC.SrcTexIdx     = SrcIdx;
        PC.PrevMipTexIdx = SrcIdx;
        PC.DstUavIdx     = Ctx.GetTexture(Dst)->GetBindlessUAVIndex();
        PC.SamplerIdx    = LinearSampler->GetBindlessIndex();
        PC.DstWidth      = W;
        PC.DstHeight     = H;
        PC.Threshold     = 0.0f;
        PC.FilterRadius  = 1.0f;
        Cmd.SetPushConstants(&PC, sizeof(PC));
        Cmd.Dispatch((W + 7u) / 8u, (H + 7u) / 8u, 1u);
    });

    FRDGTextureHandle LowTex = DownMips[NumMips - 1u];
    for (int32 m = static_cast<int32>(NumMips) - 2; m >= 0; --m)
    {
        const FString PassName = FString("SPDBloom_Upsample_") + std::to_string(m);
        FRDGTextureHandle CurrMip = DownMips[m];
        FRDGTextureHandle DstUp = UpMips[m];
        Builder.AddPass(PassName.c_str(),
            { { LowTex, ERHIAccess::SRVCompute }, { CurrMip, ERHIAccess::SRVCompute } },
            { { DstUp, ERHIAccess::UAVCompute } },
            [this, LowTex, CurrMip, DstUp, W = MW[m], H = MH[m]](FRDGPassExecuteContext& Ctx)
        {
            auto& Cmd = Ctx.RHICmdList;
            Cmd.SetComputePipeline(BloomUpsamplePSO);
            FBloomUpsamplePC PC{};
            PC.SrcTexIdx     = Ctx.GetTexture(LowTex)->GetBindlessIndex();
            PC.PrevMipTexIdx = Ctx.GetTexture(CurrMip)->GetBindlessIndex();
            PC.DstUavIdx     = Ctx.GetTexture(DstUp)->GetBindlessUAVIndex();
            PC.SamplerIdx    = LinearSampler->GetBindlessIndex();
            PC.DstWidth      = W;
            PC.DstHeight     = H;
            PC.Threshold     = 0.0f;
            PC.FilterRadius  = std::max(0.5f, FilterRadius);
            Cmd.SetPushConstants(&PC, sizeof(PC));
            Cmd.Dispatch((W + 7u) / 8u, (H + 7u) / 8u, 1u);
        });
        LowTex = DstUp;
    }

    return UpMips[0];
}
