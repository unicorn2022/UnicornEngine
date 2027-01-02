#include "BilateralDenoiserPass.h"
#include "DynamicRHI.h"
#include "ShaderCompiler.h"

namespace
{
    struct FBilateralViewGPU
    {
        uint32 HalfW;
        uint32 HalfH;
        float NearZ;
        uint32 Pad;
    };

    struct FBilateralPC
    {
        uint32 ViewBufIdx;
        uint32 SrcRadIdx;
        uint32 DepthIdx;
        uint32 GBufferBIdx;
        uint32 NearestSamplerIdx;
        uint32 OutRadUavIdx;
        uint32 StepSize;
        uint32 Pad;
    };
}

FBilateralDenoiserPass::FBilateralDenoiserPass()
{
    Desc.TypeName = "BilateralDenoiserPass";
    Desc.StageId = "GIDenoiser";
    Desc.DisplayName = LOCTEXT("Pass_Denoiser_Bilateral", "GI 降噪: 联合双边滤波");
    Desc.Category = LOCTEXT("Cat_Denoiser", "GI 降噪");
    Desc.BriefDescription = LOCTEXT("Pass_Denoiser_Bilateral_Brief",
        "纯空域 2 轮 5×5 深度 + 法线 + 亮度联合双边滤波（零历史帧依赖、零拖影），适合高速运动场景或与时空降噪算法对比。");
    Desc.Inputs = {
        { "RawGIIrradiance", LOCTEXT("Pin_RawGI", "原始 GI 辐照度"),     LOCTEXT("Pin_RawGI_D", "来自全局光照阶段的半分辨率原始信号"), EPassPinDirection::Input, EPassResourceKind::Texture2D, EPixelFormat::R16G16B16A16_SFLOAT, 0.5f },
        { "SceneDepth",      LOCTEXT("Pin_Depth", "场景深度 (D32F)"),     LOCTEXT("Pin_Depth_D", "反向 Z 深度"), EPassPinDirection::Input, EPassResourceKind::Texture2D, EPixelFormat::D32_SFLOAT },
        { "GBuffer_NormalRoughness", LOCTEXT("Pin_GBuffer_NormalRoughness", "法线/粗糙度/清漆 (NormalRoughness)"), LOCTEXT("Pin_GBB_D", "八面体法线"), EPassPinDirection::Input, EPassResourceKind::Texture2D, EPixelFormat::R16G16B16A16_UNORM }
    };
    Desc.Outputs = {
        { "DenoisedGIIrradiance", LOCTEXT("Pin_DenoisedGI", "降噪后 GI 辐照度"), LOCTEXT("Pin_DenoisedGI_D", "输出给光照合成阶段"), EPassPinDirection::Output, EPassResourceKind::Texture2D, EPixelFormat::R16G16B16A16_SFLOAT, 0.5f }
    };
}

FPassMemoryFootprint FBilateralDenoiserPass::GetMemoryFootprint(const FIntPoint& ViewportSize) const
{
    const uint64 HalfW = static_cast<uint64>(std::max(1, ViewportSize.X / 2));
    const uint64 HalfH = static_cast<uint64>(std::max(1, ViewportSize.Y / 2));
    const uint64 HalfPixels = HalfW * HalfH;
    FPassMemoryFootprint FP;
    FP.GpuPersistentBytes = GMaxFramesInFlight * sizeof(FBilateralViewGPU);
    FP.GpuTransientEstBytes = HalfPixels * 8ull * 2ull;
    return FP;
}

bool FBilateralDenoiserPass::Initialize(FDynamicRHI& RHI)
{
    NearestClampSampler = RHI.CreateSampler({ ESamplerFilter::Nearest, ESamplerAddressMode::ClampToEdge, 1.0f });
    auto Out = FShaderCompilerManager::Get().CompileShader({ "/Features/Denoiser/Bilateral/BilateralDenoise.usf", "MainCS", EShaderFrequency::Compute });
    if (!Out.bSuccess) return false;
    auto Shader = RHI.CreateShader(EShaderFrequency::Compute, Out.SpirvBytes, "MainCS", "BilateralDenoiser_CS");
    FilterPSO = Shader ? RHI.CreateComputePipelineState(Shader, "BilateralDenoiser_PSO") : nullptr;

    for (uint32 i = 0; i < GMaxFramesInFlight; ++i)
    {
        FRHIBufferDesc UDesc;
        UDesc.SizeBytes = sizeof(FBilateralViewGPU);
        UDesc.Stride = 16;
        UDesc.Usage = EBufferUsageFlags::StorageBuffer | EBufferUsageFlags::CpuVisible;
        UDesc.DebugName = "BilateralDenoiser_View_" + std::to_string(i);
        ViewBuffers[i] = RHI.CreateBuffer(UDesc, nullptr);
    }
    return NearestClampSampler && FilterPSO;
}

void FBilateralDenoiserPass::Shutdown()
{
    for (uint32 i = 0; i < GMaxFramesInFlight; ++i) ViewBuffers[i].reset();
    FilterPSO.reset();
    NearestClampSampler.reset();
}

FRDGTextureHandle FBilateralDenoiserPass::AddToRDG(
    FRDGBuilder& Builder,
    const FGBufferTargets& GBuffer,
    FRDGTextureHandle RawGIIrradiance,
    const FSceneView& View,
    uint64 FrameIndex,
    bool bUseBayerJitter)
{
    if (!RawGIIrradiance.IsValid() || !FilterPSO) return RawGIIrradiance;

    const FRHITextureDesc RawDesc = Builder.GetTextureDesc(RawGIIrradiance);
    const uint32 HalfW = (RawDesc.Width  > 0u) ? RawDesc.Width  : std::max(1u, static_cast<uint32>(std::max(1, View.ViewportSize.X)) / 2u);
    const uint32 HalfH = (RawDesc.Height > 0u) ? RawDesc.Height : std::max(1u, static_cast<uint32>(std::max(1, View.ViewportSize.Y)) / 2u);
    const uint32 Slot = static_cast<uint32>(FrameIndex % GMaxFramesInFlight);
    FRHIBufferRef ActiveViewBuf = ViewBuffers[Slot];
    const uint32 PackedJitterFrame = (bUseBayerJitter ? 0x80000000u : 0u) | (static_cast<uint32>(FrameIndex) & 0x7FFFFFFFu);
    FBilateralViewGPU ViewGPU{ HalfW, HalfH, View.NearZ, PackedJitterFrame };

    FRHITextureDesc HalfDesc{ HalfW, HalfH, 1, 1, EPixelFormat::R16G16B16A16_SFLOAT, ETextureUsageFlags::Sampled | ETextureUsageFlags::Storage };
    FRDGTextureHandle TmpTex = Builder.CreateTexture("Bilateral_Tmp", HalfDesc);
    FRDGTextureHandle OutTex = Builder.CreateTexture("Bilateral_DenoisedGI", HalfDesc);

    const uint32 GroupsX = (HalfW + 7u) / 8u;
    const uint32 GroupsY = (HalfH + 7u) / 8u;

    Builder.AddPass("Bilateral_Pass0",
        { { RawGIIrradiance, ERHIAccess::SRVCompute }, { GBuffer.SceneDepth, ERHIAccess::SRVCompute }, { GBuffer.GBufferB, ERHIAccess::SRVCompute } },
        { { TmpTex, ERHIAccess::UAVCompute } },
        [this, ActiveViewBuf, ViewGPU, RawGIIrradiance, GBuffer, TmpTex, GroupsX, GroupsY](FRDGPassExecuteContext& Ctx)
    {
        auto& Cmd = Ctx.RHICmdList;
        Cmd.UpdateBuffer(ActiveViewBuf, &ViewGPU, sizeof(ViewGPU));
        Cmd.SetComputePipeline(FilterPSO);
        FBilateralPC PC{};
        PC.ViewBufIdx        = ActiveViewBuf->GetBindlessIndex();
        PC.SrcRadIdx         = Ctx.GetTexture(RawGIIrradiance)->GetBindlessIndex();
        PC.DepthIdx          = Ctx.GetTexture(GBuffer.SceneDepth)->GetBindlessIndex();
        PC.GBufferBIdx       = Ctx.GetTexture(GBuffer.GBufferB)->GetBindlessIndex();
        PC.NearestSamplerIdx = NearestClampSampler->GetBindlessIndex();
        PC.OutRadUavIdx      = Ctx.GetTexture(TmpTex)->GetBindlessUAVIndex();
        PC.StepSize          = 1u;
        Cmd.SetPushConstants(&PC, sizeof(PC));
        Cmd.Dispatch(GroupsX, GroupsY, 1u);
    });

    Builder.AddPass("Bilateral_Pass1",
        { { TmpTex, ERHIAccess::SRVCompute }, { GBuffer.SceneDepth, ERHIAccess::SRVCompute }, { GBuffer.GBufferB, ERHIAccess::SRVCompute } },
        { { OutTex, ERHIAccess::UAVCompute } },
        [this, ActiveViewBuf, TmpTex, GBuffer, OutTex, GroupsX, GroupsY](FRDGPassExecuteContext& Ctx)
    {
        auto& Cmd = Ctx.RHICmdList;
        Cmd.SetComputePipeline(FilterPSO);
        FBilateralPC PC{};
        PC.ViewBufIdx        = ActiveViewBuf->GetBindlessIndex();
        PC.SrcRadIdx         = Ctx.GetTexture(TmpTex)->GetBindlessIndex();
        PC.DepthIdx          = Ctx.GetTexture(GBuffer.SceneDepth)->GetBindlessIndex();
        PC.GBufferBIdx       = Ctx.GetTexture(GBuffer.GBufferB)->GetBindlessIndex();
        PC.NearestSamplerIdx = NearestClampSampler->GetBindlessIndex();
        PC.OutRadUavIdx      = Ctx.GetTexture(OutTex)->GetBindlessUAVIndex();
        PC.StepSize          = 2u;
        Cmd.SetPushConstants(&PC, sizeof(PC));
        Cmd.Dispatch(GroupsX, GroupsY, 1u);
    });

    return OutTex;
}
