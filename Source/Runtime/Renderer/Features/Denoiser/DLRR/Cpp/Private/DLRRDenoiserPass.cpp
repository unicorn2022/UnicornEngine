#include "DLRRDenoiserPass.h"
#include "DynamicRHI.h"
#include "ShaderCompiler.h"
#include <cstring>

namespace
{
    struct FDLRRGuidePackPC
    {
        uint32 TexAIdx;
        uint32 TexBIdx;
        uint32 TexCIdx;
        uint32 OutDiffAlbedoIdx;
        uint32 OutSpecAlbedoIdx;
        uint32 OutNormalRoughIdx;
        uint32 OutLinearDepthIdx;
        uint32 OutSpecHitDistIdx;
        uint32 OutColorIdx;
        uint32 NoisyGITexIdx;
        float  NearZ;
        uint32 ModeFlags;
        float  InvViewProj[16];
        float  CameraPos[3];
        uint32 PackedSize;
    };
    static_assert(sizeof(FDLRRGuidePackPC) == 128, "FDLRRGuidePackPC must fit in 128B Vulkan push constants");

    FRHIComputePipelineStateRef LoadDLRRGuidePackPSO(FDynamicRHI& RHI)
    {
        auto& SCM = FShaderCompilerManager::Get();
        const auto CSOut = SCM.CompileShader({ "/Features/Denoiser/DLRR/DLRRGuidePack.usf", "MainCS", EShaderFrequency::Compute });
        if (!CSOut.bSuccess) return nullptr;
        return RHI.CreateComputePipelineState(
            RHI.CreateShader(EShaderFrequency::Compute, CSOut.SpirvBytes, "MainCS", "DLRRGuidePack_CS"),
            "DLRRGuidePack_PSO");
    }
}

// ============================================================================
// Raster GI Denoiser: FDLRRDenoiserPass
// ============================================================================
FDLRRDenoiserPass::FDLRRDenoiserPass()
{
    Desc.TypeName = "DLRRDenoiserPass";
    Desc.StageId = "GIDenoiser";
    Desc.DisplayName = LOCTEXT("Pass_DLRR", "NVIDIA DLRR (NGX 硬件光线重建)");
    Desc.Category = LOCTEXT("Cat_GI", "全局光照");
    Desc.BriefDescription = LOCTEXT("Pass_DLRR_Brief",
        "基于 NVIDIA NGX SDK 的硬件 DLSS Ray Reconstruction (DLRR) 光线重建降噪器：自动打包 G-Buffer 反照率/法线粗糙度/线性深度引导缓冲并调用 Tensor Core 神经重建；非 RTX 设备自动回退至 SVGFDenoiserPass。");
    Desc.Inputs = {
        { "NoisyGI",      LOCTEXT("Pin_NoisyGI", "原始噪点 GI"), LOCTEXT("Pin_NoisyGI_D", ""), EPassPinDirection::Input, EPassResourceKind::Texture2D, EPixelFormat::R16G16B16A16_SFLOAT },
        { "MotionVector", LOCTEXT("Pin_DLRR_MV", "运动矢量"),    LOCTEXT("Pin_DLRR_MV_D", ""), EPassPinDirection::Input, EPassResourceKind::Texture2D, EPixelFormat::R16G16_SFLOAT }
    };
    Desc.Outputs = {
        { "ReconstructedHDR", LOCTEXT("Pin_DLRROut", "神经重建 HDR"), LOCTEXT("Pin_DLRROut_D", ""), EPassPinDirection::Output, EPassResourceKind::Texture2D, EPixelFormat::R16G16B16A16_SFLOAT }
    };
}

bool FDLRRDenoiserPass::Initialize(FDynamicRHI& RHI)
{
    FNvidiaDLSSContext::Get().Initialize(RHI);
    GuidePackPSO = LoadDLRRGuidePackPSO(RHI);
    return true;
}

void FDLRRDenoiserPass::Shutdown()
{
    GuidePackPSO.reset();
}

FPassMemoryFootprint FDLRRDenoiserPass::GetMemoryFootprint(const FIntPoint& ViewportSize) const
{
    FPassMemoryFootprint FP;
    const uint64 Pixels = static_cast<uint64>(std::max(1, ViewportSize.X)) * static_cast<uint64>(std::max(1, ViewportSize.Y));
    FP.GpuTransientEstBytes = IsHardwareActive() ? (Pixels * (8ull * 4ull + 4ull * 2ull)) : 0ull;
    return FP;
}

FRDGTextureHandle FDLRRDenoiserPass::AddToRDG(
    FRDGBuilder& Builder,
    FRDGTextureHandle NoisyGI,
    const FGBufferTargets& GBuffer,
    const FSceneView& View)
{
    if (!IsHardwareActive() || !NoisyGI.IsValid() ||
        !GBuffer.GBufferA.IsValid() || !GBuffer.GBufferB.IsValid() ||
        !GBuffer.SceneDepth.IsValid() || !GBuffer.MotionVector.IsValid())
    {
        return FRDGTextureHandle{};
    }

    const uint32 W = static_cast<uint32>(std::max(1, View.ViewportSize.X));
    const uint32 H = static_cast<uint32>(std::max(1, View.ViewportSize.Y));
    const ETextureUsageFlags Flags = ETextureUsageFlags::Storage | ETextureUsageFlags::Sampled;

    FRDGTextureHandle DiffAlbedo  = Builder.CreateTexture("DLRR_DiffuseAlbedo",   { W, H, 1, 1, EPixelFormat::R16G16B16A16_SFLOAT, Flags });
    FRDGTextureHandle SpecAlbedo  = Builder.CreateTexture("DLRR_SpecularAlbedo",  { W, H, 1, 1, EPixelFormat::R16G16B16A16_SFLOAT, Flags });
    FRDGTextureHandle NormRough   = Builder.CreateTexture("DLRR_NormalRoughness", { W, H, 1, 1, EPixelFormat::R16G16B16A16_SFLOAT, Flags });
    FRDGTextureHandle LinearDepth = Builder.CreateTexture("DLRR_LinearDepth",     { W, H, 1, 1, EPixelFormat::R32_SFLOAT, Flags });
    FRDGTextureHandle SpecHitDist = Builder.CreateTexture("DLRR_SpecHitDist",     { W, H, 1, 1, EPixelFormat::R32_SFLOAT, Flags });
    FRDGTextureHandle FullNoisyGI = Builder.CreateTexture("DLRR_FullNoisyGI",     { W, H, 1, 1, EPixelFormat::R16G16B16A16_SFLOAT, Flags });
    FRDGTextureHandle OutTex      = Builder.CreateTexture("DLRR_OutputHDR",       { W, H, 1, 1, EPixelFormat::R16G16B16A16_SFLOAT, Flags });

    Builder.AddPass("DLRR_GuidePack",
        { { GBuffer.GBufferA, ERHIAccess::SRVCompute },
          { GBuffer.GBufferB, ERHIAccess::SRVCompute },
          { GBuffer.SceneDepth, ERHIAccess::SRVCompute },
          { NoisyGI, ERHIAccess::SRVCompute } },
        { { DiffAlbedo, ERHIAccess::UAVCompute },
          { SpecAlbedo, ERHIAccess::UAVCompute },
          { NormRough, ERHIAccess::UAVCompute },
          { LinearDepth, ERHIAccess::UAVCompute },
          { SpecHitDist, ERHIAccess::UAVCompute },
          { FullNoisyGI, ERHIAccess::UAVCompute } },
        [this, GBuffer, NoisyGI, DiffAlbedo, SpecAlbedo, NormRough, LinearDepth, SpecHitDist, FullNoisyGI, W, H, View](FRDGPassExecuteContext& Ctx)
    {
        FDLRRGuidePackPC PC{};
        PC.TexAIdx           = Ctx.GetTexture(GBuffer.GBufferA)->GetBindlessIndex();
        PC.TexBIdx           = Ctx.GetTexture(GBuffer.GBufferB)->GetBindlessIndex();
        PC.TexCIdx           = Ctx.GetTexture(GBuffer.SceneDepth)->GetBindlessIndex();
        PC.OutDiffAlbedoIdx  = Ctx.GetTexture(DiffAlbedo)->GetBindlessUAVIndex();
        PC.OutSpecAlbedoIdx  = Ctx.GetTexture(SpecAlbedo)->GetBindlessUAVIndex();
        PC.OutNormalRoughIdx = Ctx.GetTexture(NormRough)->GetBindlessUAVIndex();
        PC.OutLinearDepthIdx = Ctx.GetTexture(LinearDepth)->GetBindlessUAVIndex();
        PC.OutSpecHitDistIdx = Ctx.GetTexture(SpecHitDist)->GetBindlessUAVIndex();
        PC.OutColorIdx       = Ctx.GetTexture(FullNoisyGI)->GetBindlessUAVIndex();
        PC.NoisyGITexIdx     = Ctx.GetTexture(NoisyGI)->GetBindlessIndex();
        PC.NearZ             = View.NearZ;
        PC.ModeFlags         = 2u; // Raster + bilinear upsample NoisyGI to full-res
        std::memcpy(PC.InvViewProj, View.InvViewProjMatrix.Data(), sizeof(PC.InvViewProj));
        PC.CameraPos[0] = View.CameraPosition.X;
        PC.CameraPos[1] = View.CameraPosition.Y;
        PC.CameraPos[2] = View.CameraPosition.Z;
        PC.PackedSize   = (W & 0xFFFFu) | ((H & 0xFFFFu) << 16u);

        Ctx.RHICmdList.SetComputePipeline(GuidePackPSO);
        Ctx.RHICmdList.SetPushConstants(&PC, sizeof(PC));
        Ctx.RHICmdList.Dispatch((W + 7u) / 8u, (H + 7u) / 8u, 1u);
    });

    const bool bReset = FNvidiaDLSSContext::Get().ConsumeHistoryReset();
    const FVector2D JitterPx(
        -(View.JitterOffset.X * 0.5f * static_cast<float>(W)),
        -(View.JitterOffset.Y * 0.5f * static_cast<float>(H)));
    const FVector2D MVScale(-static_cast<float>(W), -static_cast<float>(H));
    const float DeltaMs = std::max(0.1f, (View.TimeSeconds - View.PrevTimeSeconds) * 1000.0f);

    Builder.AddPass("NVIDIA_DLRR_Evaluate",
        { { FullNoisyGI, ERHIAccess::SRVCompute },
          { DiffAlbedo, ERHIAccess::SRVCompute },
          { SpecAlbedo, ERHIAccess::SRVCompute },
          { NormRough, ERHIAccess::SRVCompute },
          { LinearDepth, ERHIAccess::SRVCompute },
          { SpecHitDist, ERHIAccess::SRVCompute },
          { GBuffer.MotionVector, ERHIAccess::SRVCompute } },
        { { OutTex, ERHIAccess::UAVCompute } },
        [FullNoisyGI, DiffAlbedo, SpecAlbedo, NormRough, LinearDepth, SpecHitDist, GBuffer, OutTex, W, H, JitterPx, MVScale, DeltaMs, bReset, View](FRDGPassExecuteContext& Ctx)
    {
        FDLSSRayReconEvalDesc Eval{};
        Eval.ColorInput      = Ctx.GetTexture(FullNoisyGI);
        Eval.ColorOutput     = Ctx.GetTexture(OutTex);
        Eval.DiffuseAlbedo   = Ctx.GetTexture(DiffAlbedo);
        Eval.SpecularAlbedo  = Ctx.GetTexture(SpecAlbedo);
        Eval.NormalRoughness = Ctx.GetTexture(NormRough);
        Eval.LinearDepth     = Ctx.GetTexture(LinearDepth);
        Eval.SpecHitDist     = Ctx.GetTexture(SpecHitDist);
        Eval.MotionVectors   = Ctx.GetTexture(GBuffer.MotionVector);
        Eval.RenderSize      = { static_cast<int32>(W), static_cast<int32>(H) };
        Eval.OutputSize      = { static_cast<int32>(W), static_cast<int32>(H) };
        Eval.JitterOffsetPx  = JitterPx;
        Eval.MVScale         = MVScale;
        Eval.WorldToView     = View.ViewMatrix;
        Eval.ViewToClip      = View.ProjMatrix;
        Eval.FrameTimeDeltaMs = DeltaMs;
        Eval.bReset          = bReset;
        Eval.Quality         = EDLSSQualityMode::DLAA;

        Ctx.RHICmdList.ExecuteCustomNative([Eval](void* VkCmd)
        {
            FNvidiaDLSSContext::Get().EvaluateRayReconstruction(VkCmd, Eval);
        });
    });

    return OutTex;
}

// ============================================================================
// Pure Ray Tracing Denoiser: FRayTracingDLRRDenoiserPass
// ============================================================================
FRayTracingDLRRDenoiserPass::FRayTracingDLRRDenoiserPass()
{
    Desc.TypeName = "RayTracingDLRRDenoiserPass";
    Desc.StageId = "RayTracingDenoiser";
    Desc.DisplayName = LOCTEXT("Pass_RT_DLRR", "光追降噪: NVIDIA DLRR (NGX 硬件光线重建)");
    Desc.Category = LOCTEXT("Cat_PathTracing", "纯光追管线");
    Desc.BriefDescription = LOCTEXT("Pass_RT_DLRR_Brief",
        "基于 NVIDIA NGX SDK 的纯光追硬件 DLSS Ray Reconstruction (DLRR) 神经降噪器：直接消费主表面/PSR 展开引导 AOV（反照率、法线粗糙度、线性深度与首跳击中距离）；非 RTX 设备自动透传。");
    Desc.Inputs = {
        { "InputHDR",           LOCTEXT("Pin_RTDLRR_In",  "输入 HDR"),          LOCTEXT("Pin_RTDLRR_In_D",  ""), EPassPinDirection::Input, EPassResourceKind::Texture2D, EPixelFormat::R16G16B16A16_SFLOAT },
        { "PTGuideAlbedo",      LOCTEXT("Pin_RTDLRR_Alb", "反照率/粗糙度 AOV"), LOCTEXT("Pin_RTDLRR_Alb_D", ""), EPassPinDirection::Input, EPassResourceKind::Texture2D, EPixelFormat::R16G16B16A16_SFLOAT },
        { "PTGuideNormalDepth", LOCTEXT("Pin_RTDLRR_ND",  "法线/线性深度 AOV"), LOCTEXT("Pin_RTDLRR_ND_D",  ""), EPassPinDirection::Input, EPassResourceKind::Texture2D, EPixelFormat::R32G32B32A32_SFLOAT }
    };
    Desc.Outputs = {
        { "DenoisedHDR",        LOCTEXT("Pin_RTDLRR_Out", "降噪 HDR 输出"),     LOCTEXT("Pin_RTDLRR_Out_D", ""), EPassPinDirection::Output, EPassResourceKind::Texture2D, EPixelFormat::R16G16B16A16_SFLOAT }
    };
}

bool FRayTracingDLRRDenoiserPass::Initialize(FDynamicRHI& RHI)
{
    FNvidiaDLSSContext::Get().Initialize(RHI);
    GuidePackPSO = LoadDLRRGuidePackPSO(RHI);
    return true;
}

void FRayTracingDLRRDenoiserPass::Shutdown()
{
    GuidePackPSO.reset();
}

FPassMemoryFootprint FRayTracingDLRRDenoiserPass::GetMemoryFootprint(const FIntPoint& ViewportSize) const
{
    FPassMemoryFootprint FP;
    const uint64 Pixels = static_cast<uint64>(std::max(1, ViewportSize.X)) * static_cast<uint64>(std::max(1, ViewportSize.Y));
    FP.GpuTransientEstBytes = IsHardwareActive() ? (Pixels * (8ull * 4ull + 4ull * 2ull)) : 0ull;
    return FP;
}

FRDGTextureHandle FRayTracingDLRRDenoiserPass::AddToRDG(
    FRDGBuilder& Builder,
    FRDGTextureHandle InputHDR,
    const FPathTracingGuides& Guides,
    const FSceneView& View)
{
    if (!IsHardwareActive() || !InputHDR.IsValid() ||
        !Guides.AlbedoRoughness.IsValid() || !Guides.NormalDepth.IsValid() ||
        !Guides.Emissive.IsValid() || !Guides.MotionVector.IsValid())
    {
        return InputHDR;
    }

    const uint32 W = static_cast<uint32>(std::max(1, View.ViewportSize.X));
    const uint32 H = static_cast<uint32>(std::max(1, View.ViewportSize.Y));
    const ETextureUsageFlags Flags = ETextureUsageFlags::Storage | ETextureUsageFlags::Sampled;

    FRDGTextureHandle DiffAlbedo  = Builder.CreateTexture("RT_DLRR_DiffuseAlbedo",   { W, H, 1, 1, EPixelFormat::R16G16B16A16_SFLOAT, Flags });
    FRDGTextureHandle SpecAlbedo  = Builder.CreateTexture("RT_DLRR_SpecularAlbedo",  { W, H, 1, 1, EPixelFormat::R16G16B16A16_SFLOAT, Flags });
    FRDGTextureHandle NormRough   = Builder.CreateTexture("RT_DLRR_NormalRoughness", { W, H, 1, 1, EPixelFormat::R16G16B16A16_SFLOAT, Flags });
    FRDGTextureHandle LinearDepth = Builder.CreateTexture("RT_DLRR_LinearDepth",     { W, H, 1, 1, EPixelFormat::R32_SFLOAT, Flags });
    FRDGTextureHandle SpecHitDist = Builder.CreateTexture("RT_DLRR_SpecHitDist",     { W, H, 1, 1, EPixelFormat::R32_SFLOAT, Flags });
    FRDGTextureHandle OutTex      = Builder.CreateTexture("DenoisedHDR",             { W, H, 1, 1, EPixelFormat::R16G16B16A16_SFLOAT, Flags });

    Builder.AddPass("RT_DLRR_GuidePack",
        { { Guides.AlbedoRoughness, ERHIAccess::SRVCompute },
          { Guides.NormalDepth, ERHIAccess::SRVCompute },
          { Guides.Emissive, ERHIAccess::SRVCompute } },
        { { DiffAlbedo, ERHIAccess::UAVCompute },
          { SpecAlbedo, ERHIAccess::UAVCompute },
          { NormRough, ERHIAccess::UAVCompute },
          { LinearDepth, ERHIAccess::UAVCompute },
          { SpecHitDist, ERHIAccess::UAVCompute } },
        [this, Guides, DiffAlbedo, SpecAlbedo, NormRough, LinearDepth, SpecHitDist, W, H, View](FRDGPassExecuteContext& Ctx)
    {
        FDLRRGuidePackPC PC{};
        PC.TexAIdx           = Ctx.GetTexture(Guides.AlbedoRoughness)->GetBindlessIndex();
        PC.TexBIdx           = Ctx.GetTexture(Guides.NormalDepth)->GetBindlessIndex();
        PC.TexCIdx           = Ctx.GetTexture(Guides.Emissive)->GetBindlessIndex();
        PC.OutDiffAlbedoIdx  = Ctx.GetTexture(DiffAlbedo)->GetBindlessUAVIndex();
        PC.OutSpecAlbedoIdx  = Ctx.GetTexture(SpecAlbedo)->GetBindlessUAVIndex();
        PC.OutNormalRoughIdx = Ctx.GetTexture(NormRough)->GetBindlessUAVIndex();
        PC.OutLinearDepthIdx = Ctx.GetTexture(LinearDepth)->GetBindlessUAVIndex();
        PC.OutSpecHitDistIdx = Ctx.GetTexture(SpecHitDist)->GetBindlessUAVIndex();
        PC.OutColorIdx       = 0u;
        PC.NoisyGITexIdx     = 0u;
        PC.NearZ             = View.NearZ;
        PC.ModeFlags         = 1u;
        std::memcpy(PC.InvViewProj, View.InvViewProjMatrix.Data(), sizeof(PC.InvViewProj));
        PC.CameraPos[0] = View.CameraPosition.X;
        PC.CameraPos[1] = View.CameraPosition.Y;
        PC.CameraPos[2] = View.CameraPosition.Z;
        PC.PackedSize   = (W & 0xFFFFu) | ((H & 0xFFFFu) << 16u);

        Ctx.RHICmdList.SetComputePipeline(GuidePackPSO);
        Ctx.RHICmdList.SetPushConstants(&PC, sizeof(PC));
        Ctx.RHICmdList.Dispatch((W + 7u) / 8u, (H + 7u) / 8u, 1u);
    });

    const bool bReset = FNvidiaDLSSContext::Get().ConsumeHistoryReset();
    const FVector2D MVScale(-static_cast<float>(W), -static_cast<float>(H));
    const float DeltaMs = std::max(0.1f, (View.TimeSeconds - View.PrevTimeSeconds) * 1000.0f);

    Builder.AddPass("NVIDIA_RT_DLRR_Evaluate",
        { { InputHDR, ERHIAccess::SRVCompute },
          { DiffAlbedo, ERHIAccess::SRVCompute },
          { SpecAlbedo, ERHIAccess::SRVCompute },
          { NormRough, ERHIAccess::SRVCompute },
          { LinearDepth, ERHIAccess::SRVCompute },
          { SpecHitDist, ERHIAccess::SRVCompute },
          { Guides.MotionVector, ERHIAccess::SRVCompute } },
        { { OutTex, ERHIAccess::UAVCompute } },
        [InputHDR, DiffAlbedo, SpecAlbedo, NormRough, LinearDepth, SpecHitDist, Guides, OutTex, W, H, MVScale, DeltaMs, bReset, View](FRDGPassExecuteContext& Ctx)
    {
        FDLSSRayReconEvalDesc Eval{};
        Eval.ColorInput      = Ctx.GetTexture(InputHDR);
        Eval.ColorOutput     = Ctx.GetTexture(OutTex);
        Eval.DiffuseAlbedo   = Ctx.GetTexture(DiffAlbedo);
        Eval.SpecularAlbedo  = Ctx.GetTexture(SpecAlbedo);
        Eval.NormalRoughness = Ctx.GetTexture(NormRough);
        Eval.LinearDepth     = Ctx.GetTexture(LinearDepth);
        Eval.SpecHitDist     = Ctx.GetTexture(SpecHitDist);
        Eval.MotionVectors   = Ctx.GetTexture(Guides.MotionVector);
        Eval.RenderSize      = { static_cast<int32>(W), static_cast<int32>(H) };
        Eval.OutputSize      = { static_cast<int32>(W), static_cast<int32>(H) };
        Eval.JitterOffsetPx  = { 0.0f, 0.0f };
        Eval.MVScale         = MVScale;
        Eval.WorldToView     = View.ViewMatrix;
        Eval.ViewToClip      = View.ProjMatrix;
        Eval.FrameTimeDeltaMs = DeltaMs;
        Eval.bReset          = bReset;
        Eval.Quality         = EDLSSQualityMode::DLAA;

        Ctx.RHICmdList.ExecuteCustomNative([Eval](void* VkCmd)
        {
            FNvidiaDLSSContext::Get().EvaluateRayReconstruction(VkCmd, Eval);
        });
    });

    return OutTex;
}
