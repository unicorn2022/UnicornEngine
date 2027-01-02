#include "AccumulationDoFPass.h"
#include "DynamicRHI.h"
#include "ShaderCompiler.h"

namespace
{
    struct FDoFGatherPC
    {
        uint32 SceneHDRTexIdx;
        uint32 SceneDepthTexIdx;
        uint32 OutDoFUavIdx;
        uint32 LinearSamplerIdx;
        uint32 NearestSamplerIdx;
        uint32 ViewportWidth;
        uint32 ViewportHeight;
        uint32 DilatedTileTexIdx;
        float FocusDistanceCm;
        float MaxCoCRadiusPx;
        float NearZ;
        float ApertureScale;
    };
    static_assert(sizeof(FDoFGatherPC) == 48, "FDoFGatherPC must be 48 bytes");
}

FAccumulationDoFPass::FAccumulationDoFPass()
{
    Desc.TypeName = "AccumulationDoFPass";
    Desc.StageId = "AccumulationDoF";
    Desc.DisplayName = LOCTEXT("Pass_AccumDoF", "物理景深: 薄透镜 CoC 散景汇聚");
    Desc.Category = LOCTEXT("Cat_PostProcess", "后处理");
    Desc.BriefDescription = LOCTEXT("Pass_AccumDoF_Brief",
        "基于 Reversed-Z 场景深度计算薄透镜弥散圆 (CoC) 半径，执行前景/背景加权分离的 16 采样 Vogel-Disk 散景汇聚。默认光圈为 0（清晰针孔），调大 ApertureScale 即可启用景深虚化。");
    Desc.Inputs = {
        { "SceneHDR",   LOCTEXT("Pin_HDR", "高动态光照颜色 (HDR)"), LOCTEXT("Pin_HDR_D", "待施加景深的线性 HDR"), EPassPinDirection::Input, EPassResourceKind::Texture2D, EPixelFormat::R16G16B16A16_SFLOAT },
        { "SceneDepth", LOCTEXT("Pin_Depth", "场景深度"),           LOCTEXT("Pin_Depth_D", "Reversed-Z 场景深度"), EPassPinDirection::Input, EPassResourceKind::Texture2D, EPixelFormat::D32_SFLOAT }
    };
    Desc.Outputs = {
        { "DoFHDR", LOCTEXT("Pin_DoFHDR", "景深输出 HDR"), LOCTEXT("Pin_DoFHDR_D", "施加薄透镜散景后的线性 HDR"), EPassPinDirection::Output, EPassResourceKind::Texture2D, EPixelFormat::R16G16B16A16_SFLOAT }
    };
}

FPassMemoryFootprint FAccumulationDoFPass::GetMemoryFootprint(const FIntPoint& ViewportSize) const
{
    const uint64 Pixels = static_cast<uint64>(std::max(1, ViewportSize.X)) * static_cast<uint64>(std::max(1, ViewportSize.Y));
    FPassMemoryFootprint FP{};
    FP.GpuTransientEstBytes = Pixels * 8ull;
    return FP;
}

bool FAccumulationDoFPass::Initialize(FDynamicRHI& RHI)
{
    LinearSampler  = RHI.CreateSampler({ ESamplerFilter::Linear,  ESamplerAddressMode::ClampToEdge, 1.0f });
    NearestSampler = RHI.CreateSampler({ ESamplerFilter::Nearest, ESamplerAddressMode::ClampToEdge, 1.0f });

    auto& SCM = FShaderCompilerManager::Get();
    const auto FlatOut   = SCM.CompileShader({ "/Features/PostProcess/AccumulationDoF.usf", "DoFTileFlattenCS", EShaderFrequency::Compute });
    const auto DilateOut = SCM.CompileShader({ "/Features/PostProcess/AccumulationDoF.usf", "DoFTileDilateCS",  EShaderFrequency::Compute });
    const auto Out       = SCM.CompileShader({ "/Features/PostProcess/AccumulationDoF.usf", "GatherBokehDoFCS", EShaderFrequency::Compute });
    if (!FlatOut.bSuccess || !DilateOut.bSuccess || !Out.bSuccess)
    {
        return false;
    }

    TileFlattenPSO = RHI.CreateComputePipelineState(
        RHI.CreateShader(EShaderFrequency::Compute, FlatOut.SpirvBytes, "DoFTileFlattenCS", "AccumulationDoF_FlattenCS"),
        "AccumulationDoF_FlattenPSO");
    TileDilatePSO = RHI.CreateComputePipelineState(
        RHI.CreateShader(EShaderFrequency::Compute, DilateOut.SpirvBytes, "DoFTileDilateCS", "AccumulationDoF_DilateCS"),
        "AccumulationDoF_DilatePSO");
    GatherDoFPSO = RHI.CreateComputePipelineState(
        RHI.CreateShader(EShaderFrequency::Compute, Out.SpirvBytes, "GatherBokehDoFCS", "AccumulationDoF_CS"),
        "AccumulationDoF_PSO");

    return LinearSampler && NearestSampler && TileFlattenPSO && TileDilatePSO && GatherDoFPSO;
}

void FAccumulationDoFPass::Shutdown()
{
    GatherDoFPSO.reset();
    TileDilatePSO.reset();
    TileFlattenPSO.reset();
    NearestSampler.reset();
    LinearSampler.reset();
}

FRDGTextureHandle FAccumulationDoFPass::AddToRDG(
    FRDGBuilder& Builder,
    FRDGTextureHandle SceneHDR,
    FRDGTextureHandle SceneDepth,
    const FSceneView& View)
{
    if (ApertureScale <= 1e-4f || !TileFlattenPSO || !TileDilatePSO || !GatherDoFPSO ||
        !LinearSampler || !NearestSampler || !SceneHDR.IsValid() || !SceneDepth.IsValid())
    {
        return SceneHDR;
    }

    const FRHITextureDesc SrcDesc = Builder.GetTextureDesc(SceneHDR);
    const uint32 W = (SrcDesc.Width > 0u) ? SrcDesc.Width : static_cast<uint32>(std::max(1, View.ViewportSize.X));
    const uint32 H = (SrcDesc.Height > 0u) ? SrcDesc.Height : static_cast<uint32>(std::max(1, View.ViewportSize.Y));
    const uint32 TileW = (W + 7u) / 8u;
    const uint32 TileH = (H + 7u) / 8u;

    FRDGTextureHandle TileCoC = Builder.CreateTexture("DoF_TileCoC",
        { TileW, TileH, 1, 1, EPixelFormat::R16G16_SFLOAT,
          ETextureUsageFlags::Storage | ETextureUsageFlags::Sampled });
    FRDGTextureHandle DilatedTileCoC = Builder.CreateTexture("DoF_DilatedTileCoC",
        { TileW, TileH, 1, 1, EPixelFormat::R16G16_SFLOAT,
          ETextureUsageFlags::Storage | ETextureUsageFlags::Sampled });
    FRDGTextureHandle OutHDR = Builder.CreateTexture("DoFHDR",
        { W, H, 1, 1, EPixelFormat::R16G16B16A16_SFLOAT,
          ETextureUsageFlags::Storage | ETextureUsageFlags::Sampled | ETextureUsageFlags::RenderTarget });

    const float NearZ = View.NearZ;
    const float FocusCm = std::max(1.0f, FocusDistanceCm);
    const float MaxCoC = std::clamp(MaxCoCRadiusPx, 1.0f, 24.0f);
    const float Aper = std::max(0.0f, ApertureScale);

    Builder.AddPass("DoF_TileFlatten",
        { { SceneDepth, ERHIAccess::SRVCompute } },
        { { TileCoC, ERHIAccess::UAVCompute } },
        [this, SceneDepth, TileCoC, W, H, TileW, TileH, FocusCm, MaxCoC, NearZ, Aper](FRDGPassExecuteContext& Ctx)
    {
        auto& Cmd = Ctx.RHICmdList;
        Cmd.SetComputePipeline(TileFlattenPSO);
        FDoFGatherPC PC{};
        PC.SceneDepthTexIdx  = Ctx.GetTexture(SceneDepth)->GetBindlessIndex();
        PC.OutDoFUavIdx      = Ctx.GetTexture(TileCoC)->GetBindlessUAVIndex();
        PC.NearestSamplerIdx = NearestSampler->GetBindlessIndex();
        PC.ViewportWidth     = W;
        PC.ViewportHeight    = H;
        PC.FocusDistanceCm   = FocusCm;
        PC.MaxCoCRadiusPx    = MaxCoC;
        PC.NearZ             = NearZ;
        PC.ApertureScale     = Aper;
        Cmd.SetPushConstants(&PC, sizeof(PC));
        Cmd.Dispatch(TileW, TileH, 1u);
    });

    Builder.AddPass("DoF_TileDilate",
        { { TileCoC, ERHIAccess::SRVCompute } },
        { { DilatedTileCoC, ERHIAccess::UAVCompute } },
        [this, TileCoC, DilatedTileCoC, W, H, TileW, TileH, FocusCm, MaxCoC, NearZ, Aper](FRDGPassExecuteContext& Ctx)
    {
        auto& Cmd = Ctx.RHICmdList;
        Cmd.SetComputePipeline(TileDilatePSO);
        FDoFGatherPC PC{};
        PC.OutDoFUavIdx      = Ctx.GetTexture(DilatedTileCoC)->GetBindlessUAVIndex();
        PC.NearestSamplerIdx = NearestSampler->GetBindlessIndex();
        PC.ViewportWidth     = W;
        PC.ViewportHeight    = H;
        PC.DilatedTileTexIdx = Ctx.GetTexture(TileCoC)->GetBindlessIndex();
        PC.FocusDistanceCm   = FocusCm;
        PC.MaxCoCRadiusPx    = MaxCoC;
        PC.NearZ             = NearZ;
        PC.ApertureScale     = Aper;
        Cmd.SetPushConstants(&PC, sizeof(PC));
        Cmd.Dispatch((TileW + 7u) / 8u, (TileH + 7u) / 8u, 1u);
    });

    Builder.AddPass("DoF_GatherBokeh",
        {
            { SceneHDR,       ERHIAccess::SRVCompute },
            { SceneDepth,     ERHIAccess::SRVCompute },
            { DilatedTileCoC, ERHIAccess::SRVCompute }
        },
        { { OutHDR, ERHIAccess::UAVCompute } },
        [this, SceneHDR, SceneDepth, DilatedTileCoC, OutHDR, W, H, FocusCm, MaxCoC, NearZ, Aper](FRDGPassExecuteContext& Ctx)
    {
        auto& Cmd = Ctx.RHICmdList;
        Cmd.SetComputePipeline(GatherDoFPSO);
        FDoFGatherPC PC{};
        PC.SceneHDRTexIdx    = Ctx.GetTexture(SceneHDR)->GetBindlessIndex();
        PC.SceneDepthTexIdx  = Ctx.GetTexture(SceneDepth)->GetBindlessIndex();
        PC.OutDoFUavIdx      = Ctx.GetTexture(OutHDR)->GetBindlessUAVIndex();
        PC.LinearSamplerIdx  = LinearSampler->GetBindlessIndex();
        PC.NearestSamplerIdx = NearestSampler->GetBindlessIndex();
        PC.ViewportWidth     = W;
        PC.ViewportHeight    = H;
        PC.DilatedTileTexIdx = Ctx.GetTexture(DilatedTileCoC)->GetBindlessIndex();
        PC.FocusDistanceCm   = FocusCm;
        PC.MaxCoCRadiusPx    = MaxCoC;
        PC.NearZ             = NearZ;
        PC.ApertureScale     = Aper;
        Cmd.SetPushConstants(&PC, sizeof(PC));
        Cmd.Dispatch((W + 7u) / 8u, (H + 7u) / 8u, 1u);
    });

    return OutHDR;
}
