#include "LightingCompositePass.h"
#include "DynamicRHI.h"
#include "ShaderCompiler.h"
#include "SharedGpuTypes.h"

namespace
{
    struct FLightingCompositePC
    {
        uint32 DirectHDRIdx;
        uint32 GBufferAIdx;
        uint32 GBufferBIdx;
        uint32 GBufferCIdx;
        uint32 DepthIdx;
        uint32 SSGIIIdx;
        uint32 DDGIIIdx;
        uint32 OutHDRUavIdx;
        uint32 LinearSamplerIdx;
        uint32 NearestSamplerIdx;
        uint32 BlendMode;
        uint32 ViewportWidth;
        uint32 ViewportHeight;
        float GIIntensity;
        uint32 bHasSSGI;
        uint32 bHasDDGI;
        float SkyIBLScale;
        uint32 UniformBufIdx;
    };
}

FLightingCompositePass::FLightingCompositePass()
{
    Desc.TypeName = "LightingCompositePass";
    Desc.StageId = "LightingComposite";
    Desc.DisplayName = LOCTEXT("Pass_LightComp", "光照合成阶段: PBR+GI 合成");
    Desc.Category = LOCTEXT("Cat_Composite", "光照合成");
    Desc.BriefDescription = LOCTEXT("Pass_LightComp_Brief",
        "将直接光（含 CSM 阴影与高光 IBL）与 SSGI/DDGI 漫反射间接光按当前模式与命中置信度合成至双缓冲 CompositeHDR，作为下帧 SSGI 多弹射能量反馈源。");
    Desc.Inputs = {
        { "SceneColorHDR",  LOCTEXT("Pin_HDR", "高动态光照颜色 (HDR)"), LOCTEXT("Pin_HDR_D", "直接光 + 高光 IBL"), EPassPinDirection::Input, EPassResourceKind::Texture2D, EPixelFormat::R16G16B16A16_SFLOAT },
        { "GBufferA",       LOCTEXT("Pin_GBA", "基础色/金属度 (GBufferA)"), LOCTEXT("Pin_GBA_D", "漫反射反照率"), EPassPinDirection::Input, EPassResourceKind::Texture2D, EPixelFormat::R8G8B8A8_UNORM },
        { "GBufferB",       LOCTEXT("Pin_GBB", "法线/粗糙度 (GBufferB)"),   LOCTEXT("Pin_GBB_D", "天空回退法线"), EPassPinDirection::Input, EPassResourceKind::Texture2D, EPixelFormat::R16G16B16A16_UNORM },
        { "GBufferC",       LOCTEXT("Pin_GBC", "自发光/AO (GBufferC)"),   LOCTEXT("Pin_GBC_D", "环境遮蔽 AO 与自发光"), EPassPinDirection::Input, EPassResourceKind::Texture2D, EPixelFormat::R16G16B16A16_SFLOAT },
        { "SSGIIrradiance", LOCTEXT("Pin_SSGI", "SSGI 间接辐照度"),         LOCTEXT("Pin_SSGI_D", "可选屏幕空间 GI"), EPassPinDirection::Input, EPassResourceKind::Texture2D, EPixelFormat::R16G16B16A16_SFLOAT, 0.5f },
        { "DDGIIrradiance", LOCTEXT("Pin_DDGI", "DDGI 间接辐照度"),         LOCTEXT("Pin_DDGI_D", "可选探针 GI"), EPassPinDirection::Input, EPassResourceKind::Texture2D, EPixelFormat::R16G16B16A16_SFLOAT }
    };
    Desc.Outputs = {
        { "CompositeHDR", LOCTEXT("Pin_CompHDR", "合成 HDR 颜色"), LOCTEXT("Pin_CompHDR_D", "含 GI 间接光的线性 HDR 画面"), EPassPinDirection::Output, EPassResourceKind::Texture2D, EPixelFormat::R16G16B16A16_SFLOAT }
    };
    Desc.PrivateResources = {
        { "CompositeHistory[2]", LOCTEXT("Res_CompHist", "双缓冲合成 HDR 历史"), EPassResourceKind::Texture2D, "全分辨率 RGBA16F ×2", 0, 16 * 1024 * 1024, true }
    };
}

FPassMemoryFootprint FLightingCompositePass::GetMemoryFootprint(const FIntPoint& ViewportSize) const
{
    const uint64 Pixels = static_cast<uint64>(ViewportSize.X) * static_cast<uint64>(ViewportSize.Y);
    FPassMemoryFootprint FP;
    FP.CpuPersistentBytes = 0;
    FP.GpuPersistentBytes = Pixels * 8ull * 2ull; // Double-buffered CompositeHistory
    FP.GpuTransientEstBytes = 0;
    return FP;
}

bool FLightingCompositePass::Initialize(FDynamicRHI& RHI)
{
    LinearClampSampler  = RHI.CreateSampler({ ESamplerFilter::Linear,  ESamplerAddressMode::ClampToEdge, 1.0f });
    NearestClampSampler = RHI.CreateSampler({ ESamplerFilter::Nearest, ESamplerAddressMode::ClampToEdge, 1.0f });

    auto& SCM = FShaderCompilerManager::Get();
    const auto Out = SCM.CompileShader({ "/Features/LightingComposite/LightingComposite.usf", "MainCS", EShaderFrequency::Compute });
    if (!Out.bSuccess)
    {
        return false;
    }
    CompositePSO = RHI.CreateComputePipelineState(
        RHI.CreateShader(EShaderFrequency::Compute, Out.SpirvBytes, "MainCS", "LightingComposite_CS"), "LightingComposite_PSO");
    for (uint32 i = 0; i < GMaxFramesInFlight; ++i)
    {
        UniformBuffers[i] = RHI.CreateBuffer({
            sizeof(FLightingCompositeUniformGPU), sizeof(FLightingCompositeUniformGPU),
            EBufferUsageFlags::StorageBuffer | EBufferUsageFlags::CpuVisible,
            FString("LightingComposite_Uniform_") + std::to_string(i)
        });
    }
    return LinearClampSampler && NearestClampSampler && CompositePSO && UniformBuffers[0];
}

void FLightingCompositePass::Shutdown()
{
    for (uint32 i = 0; i < GMaxFramesInFlight; ++i)
    {
        UniformBuffers[i].reset();
    }
    CompositePSO.reset();
    NearestClampSampler.reset();
    LinearClampSampler.reset();
}

void FLightingCompositePass::AddToRDG(
    FRDGBuilder& Builder,
    const FGBufferTargets& GBuffer,
    FRDGTextureHandle DirectHDR,
    FRDGTextureHandle SSGIIrradiance,
    FRDGTextureHandle DDGIIrradiance,
    FRDGTextureHandle OutputCompositeHDR,
    const FSceneView& View,
    EGIBlendMode Mode,
    float GIIntensity,
    float SkyIBLScale)
{
    if (!CompositePSO || !OutputCompositeHDR.IsValid())
    {
        return;
    }

    const uint32 W = static_cast<uint32>(std::max(1, View.ViewportSize.X));
    const uint32 H = static_cast<uint32>(std::max(1, View.ViewportSize.Y));

    TArray<FRDGTextureUsage> Reads = {
        { DirectHDR,          ERHIAccess::SRVCompute },
        { GBuffer.GBufferA,   ERHIAccess::SRVCompute },
        { GBuffer.GBufferB,   ERHIAccess::SRVCompute },
        { GBuffer.GBufferC,   ERHIAccess::SRVCompute },
        { GBuffer.SceneDepth, ERHIAccess::SRVCompute }
    };
    const bool bHasSSGI = SSGIIrradiance.IsValid();
    const bool bHasDDGI = DDGIIrradiance.IsValid();
    if (bHasSSGI) Reads.push_back({ SSGIIrradiance, ERHIAccess::SRVCompute });
    if (bHasDDGI) Reads.push_back({ DDGIIrradiance, ERHIAccess::SRVCompute });

    const uint32 Slot = static_cast<uint32>(FrameCounter++ % GMaxFramesInFlight);
    FRHIBufferRef ActiveUB = UniformBuffers[Slot];
    FLightingCompositeUniformGPU U{};
    U.InvViewProj.StoreFrom(View.InvViewProjMatrix);
    U.CameraPos = { View.CameraPosition.X, View.CameraPosition.Y, View.CameraPosition.Z };
    U.Pad0 = 0.0f;

    Builder.AddPass("LightingCompositePass", Reads, { { OutputCompositeHDR, ERHIAccess::UAVCompute } },
        [this, ActiveUB, U, DirectHDR, GBuffer, SSGIIrradiance, DDGIIrradiance, OutputCompositeHDR, W, H, Mode, GIIntensity, SkyIBLScale, bHasSSGI, bHasDDGI](FRDGPassExecuteContext& Ctx)
    {
        auto& Cmd = Ctx.RHICmdList;
        if (ActiveUB)
        {
            Cmd.UpdateBuffer(ActiveUB, &U, sizeof(U));
        }
        Cmd.SetComputePipeline(CompositePSO);
        const uint32 DirectIdx = Ctx.GetTexture(DirectHDR)->GetBindlessIndex();
        FLightingCompositePC PC{};
        PC.DirectHDRIdx      = DirectIdx;
        PC.GBufferAIdx       = Ctx.GetTexture(GBuffer.GBufferA)->GetBindlessIndex();
        PC.GBufferBIdx       = Ctx.GetTexture(GBuffer.GBufferB)->GetBindlessIndex();
        PC.GBufferCIdx       = Ctx.GetTexture(GBuffer.GBufferC)->GetBindlessIndex();
        PC.DepthIdx          = Ctx.GetTexture(GBuffer.SceneDepth)->GetBindlessIndex();
        PC.SSGIIIdx          = bHasSSGI ? Ctx.GetTexture(SSGIIrradiance)->GetBindlessIndex() : DirectIdx;
        PC.DDGIIIdx          = bHasDDGI ? Ctx.GetTexture(DDGIIrradiance)->GetBindlessIndex() : DirectIdx;
        PC.OutHDRUavIdx      = Ctx.GetTexture(OutputCompositeHDR)->GetBindlessUAVIndex();
        PC.LinearSamplerIdx  = LinearClampSampler->GetBindlessIndex();
        PC.NearestSamplerIdx = NearestClampSampler->GetBindlessIndex();
        PC.BlendMode         = static_cast<uint32>(Mode);
        PC.ViewportWidth     = W;
        PC.ViewportHeight    = H;
        PC.GIIntensity       = std::max(0.0f, GIIntensity);
        PC.bHasSSGI          = bHasSSGI ? 1u : 0u;
        PC.bHasDDGI          = bHasDDGI ? 1u : 0u;
        PC.SkyIBLScale       = std::clamp(SkyIBLScale, 0.0f, 1.0f);
        PC.UniformBufIdx     = ActiveUB ? ActiveUB->GetBindlessIndex() : UINT32_MAX;
        Cmd.SetPushConstants(&PC, sizeof(PC));
        Cmd.Dispatch((W + 7u) / 8u, (H + 7u) / 8u, 1u);
    });
}
