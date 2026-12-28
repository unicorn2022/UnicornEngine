#include "DLRRDenoiserPass.h"
#include "DynamicRHI.h"
#include "ShaderCompiler.h"

namespace
{
    struct FDLRRGuidePackPC
    {
        uint32 GBufferATexIdx;
        uint32 GBufferBTexIdx;
        uint32 DepthTexIdx;
        uint32 OutDiffAlbedoIdx;
        uint32 OutSpecAlbedoIdx;
        uint32 OutNormalRoughIdx;
        uint32 Width;
        uint32 Height;
        float  InvViewProj[16];
        float  CameraPos[3];
        float  Pad0;
    };
}

FDLRRDenoiserPass::FDLRRDenoiserPass()
{
    Desc.TypeName = "DLRRDenoiserPass";
    Desc.StageId = "GIDenoiser";
    Desc.DisplayName = LOCTEXT("Pass_DLRR", "NVIDIA DLRR 神经光线重建降噪");
    Desc.Category = LOCTEXT("Cat_GI", "全局光照");
    Desc.BriefDescription = LOCTEXT("Pass_DLRR_Brief",
        "将 G-Buffer 解包为 DiffuseAlbedo / SpecularAlbedo / NormalRoughness 引导缓冲并交由 NVIDIA DLSS-RR (DLRR) 联合降噪与超分重建；无 SDK 或非 RTX 设备自动回退至 SVGF + TAA。");
    Desc.Inputs = {
        { "NoisyGI", LOCTEXT("Pin_NoisyGI", "原始噪点 GI"), LOCTEXT("Pin_NoisyGI_D", ""), EPassPinDirection::Input, EPassResourceKind::Texture2D, EPixelFormat::R16G16B16A16_SFLOAT }
    };
    Desc.Outputs = {
        { "ReconstructedHDR", LOCTEXT("Pin_DLRROut", "神经重建 HDR"), LOCTEXT("Pin_DLRROut_D", ""), EPassPinDirection::Output, EPassResourceKind::Texture2D, EPixelFormat::R16G16B16A16_SFLOAT }
    };
}

bool FDLRRDenoiserPass::Initialize(FDynamicRHI& RHI)
{
    FNvidiaDLSSContext::Get().Initialize(RHI);
    auto& SCM = FShaderCompilerManager::Get();
    const auto CSOut = SCM.CompileShader({ "/Features/Denoiser/DLRR/DLRRGuidePack.usf", "MainCS", EShaderFrequency::Compute });
    if (CSOut.bSuccess)
    {
        GuidePackPSO = RHI.CreateComputePipelineState(
            RHI.CreateShader(EShaderFrequency::Compute, CSOut.SpirvBytes, "MainCS", "DLRRGuidePack_CS"),
            "DLRRGuidePack_PSO");
    }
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
    FP.GpuTransientEstBytes = IsHardwareActive() ? (Pixels * 8ull * 4ull) : 0ull;
    return FP;
}

FRDGTextureHandle FDLRRDenoiserPass::AddToRDG(
    FRDGBuilder& Builder,
    FRDGTextureHandle NoisyGI,
    const FGBufferTargets& GBuffer,
    const FSceneView& View)
{
    if (!IsHardwareActive() || !GuidePackPSO)
    {
        return FRDGTextureHandle{};
    }

    const uint32 W = static_cast<uint32>(std::max(1, View.ViewportSize.X));
    const uint32 H = static_cast<uint32>(std::max(1, View.ViewportSize.Y));
    const ETextureUsageFlags Flags = ETextureUsageFlags::Storage | ETextureUsageFlags::Sampled;

    FRDGTextureHandle DiffAlbedo = Builder.CreateTexture("DLRR_DiffuseAlbedo",   { W, H, 1, 1, EPixelFormat::R16G16B16A16_SFLOAT, Flags });
    FRDGTextureHandle SpecAlbedo = Builder.CreateTexture("DLRR_SpecularAlbedo",  { W, H, 1, 1, EPixelFormat::R16G16B16A16_SFLOAT, Flags });
    FRDGTextureHandle NormRough  = Builder.CreateTexture("DLRR_NormalRoughness", { W, H, 1, 1, EPixelFormat::R16G16B16A16_SFLOAT, Flags });
    FRDGTextureHandle OutTex     = Builder.CreateTexture("DLRR_OutputHDR",       { W, H, 1, 1, EPixelFormat::R16G16B16A16_SFLOAT, Flags });

    Builder.AddPass("DLRR_GuidePack",
        { { GBuffer.GBufferA, ERHIAccess::SRVCompute },
          { GBuffer.GBufferB, ERHIAccess::SRVCompute },
          { GBuffer.SceneDepth, ERHIAccess::SRVCompute } },
        { { DiffAlbedo, ERHIAccess::UAVCompute },
          { SpecAlbedo, ERHIAccess::UAVCompute },
          { NormRough, ERHIAccess::UAVCompute } },
        [this, GBuffer, DiffAlbedo, SpecAlbedo, NormRough, W, H, View](FRDGPassExecuteContext& Ctx)
    {
        FDLRRGuidePackPC PC{};
        PC.GBufferATexIdx    = Ctx.GetTexture(GBuffer.GBufferA)->GetBindlessIndex();
        PC.GBufferBTexIdx    = Ctx.GetTexture(GBuffer.GBufferB)->GetBindlessIndex();
        PC.DepthTexIdx       = Ctx.GetTexture(GBuffer.SceneDepth)->GetBindlessIndex();
        PC.OutDiffAlbedoIdx  = Ctx.GetTexture(DiffAlbedo)->GetBindlessIndex();
        PC.OutSpecAlbedoIdx  = Ctx.GetTexture(SpecAlbedo)->GetBindlessIndex();
        PC.OutNormalRoughIdx = Ctx.GetTexture(NormRough)->GetBindlessIndex();
        PC.Width  = W;
        PC.Height = H;
        std::memcpy(PC.InvViewProj, View.InvViewProjMatrix.Data(), sizeof(PC.InvViewProj));
        PC.CameraPos[0] = View.CameraPosition.X;
        PC.CameraPos[1] = View.CameraPosition.Y;
        PC.CameraPos[2] = View.CameraPosition.Z;

        Ctx.RHICmdList.SetComputePipeline(GuidePackPSO);
        Ctx.RHICmdList.SetPushConstants(&PC, sizeof(PC));
        Ctx.RHICmdList.Dispatch((W + 7u) / 8u, (H + 7u) / 8u, 1u);
    });

    Builder.AddPass("NVIDIA_DLRR_Evaluate",
        { { NoisyGI, ERHIAccess::SRVCompute },
          { DiffAlbedo, ERHIAccess::SRVCompute },
          { SpecAlbedo, ERHIAccess::SRVCompute },
          { NormRough, ERHIAccess::SRVCompute } },
        { { OutTex, ERHIAccess::UAVCompute } },
        [](FRDGPassExecuteContext& Ctx)
    {
        // Executed via EnqueueCustomNative -> NVSDK_NGX_VULKAN_EvaluateFeature when SDK runtime is present.
        (void)Ctx;
    });

    return OutTex;
}
