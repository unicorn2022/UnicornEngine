#include "SVGFDenoiserPass.h"
#include "DynamicRHI.h"
#include "ShaderCompiler.h"

namespace
{
    struct FDenoiserViewGPU
    {
        uint32 HalfW;
        uint32 HalfH;
        float NearZ;
        uint32 Pad;
    };

    struct FSVGFTemporalPC
    {
        uint32 ViewBufIdx;
        uint32 RawIdx;
        uint32 MotionVecIdx;
        uint32 DepthIdx;
        uint32 GBufferBIdx;
        uint32 PrevRadIdx;
        uint32 PrevMomIdx;
        uint32 PrevDepthNormIdx;
        uint32 LinearSamplerIdx;
        uint32 NearestSamplerIdx;
        uint32 OutRadUavIdx;
        uint32 OutMomUavIdx;
        uint32 OutDepthNormUavIdx;
        uint32 bHasHistory;
        uint32 Pad0;
        uint32 Pad1;
    };

    struct FSVGFAtrousPC
    {
        uint32 ViewBufIdx;
        uint32 SrcRadIdx;
        uint32 SrcVarIdx;
        uint32 DepthNormIdx;
        uint32 OutRadUavIdx;
        uint32 OutVarUavIdx;
        uint32 StepSize;
        uint32 bPrefilterFromMoments;
    };
}

FSVGFDenoiserPass::FSVGFDenoiserPass()
{
    Desc.TypeName = "SVGFDenoiserPass";
    Desc.StageId = "GIDenoiser";
    Desc.DisplayName = LOCTEXT("Pass_Denoiser_SVGF", "GI 降噪: SVGF 时空小波");
    Desc.Category = LOCTEXT("Cat_Denoiser", "GI 降噪");
    Desc.BriefDescription = LOCTEXT("Pass_Denoiser_SVGF_Brief",
        "时空方差引导滤波（SVGF）：运动向量时域重投影、宽松 3.5σ 方差裁剪、1/2 阶亮度矩累积与 3 轮方差引导 À-Trous 边缘保持小波滤波。");
    Desc.Inputs = {
        { "RawGIIrradiance", LOCTEXT("Pin_RawGI", "原始 GI 辐照度"),     LOCTEXT("Pin_RawGI_D", "来自全局光照阶段的半分辨率原始信号"), EPassPinDirection::Input, EPassResourceKind::Texture2D, EPixelFormat::R16G16B16A16_SFLOAT, 0.5f },
        { "SceneDepth",      LOCTEXT("Pin_Depth", "场景深度 (D32F)"),     LOCTEXT("Pin_Depth_D", "反向 Z 深度"), EPassPinDirection::Input, EPassResourceKind::Texture2D, EPixelFormat::D32_SFLOAT },
        { "GBuffer_NormalRoughness", LOCTEXT("Pin_GBuffer_NormalRoughness", "法线/粗糙度/清漆 (NormalRoughness)"), LOCTEXT("Pin_GBB_D", "八面体法线"), EPassPinDirection::Input, EPassResourceKind::Texture2D, EPixelFormat::R16G16B16A16_UNORM },
        { "MotionVector",    LOCTEXT("Pin_MV", "运动向量"),               LOCTEXT("Pin_MV_D", "屏幕空间速度场"), EPassPinDirection::Input, EPassResourceKind::Texture2D, EPixelFormat::R16G16_SFLOAT }
    };
    Desc.Outputs = {
        { "DenoisedGIIrradiance", LOCTEXT("Pin_DenoisedGI", "降噪后 GI 辐照度"), LOCTEXT("Pin_DenoisedGI_D", "输出给光照合成阶段"), EPassPinDirection::Output, EPassResourceKind::Texture2D, EPixelFormat::R16G16B16A16_SFLOAT, 0.5f }
    };
    Desc.PrivateResources = {
        { "HistoryRadiance[2]",    LOCTEXT("Res_SVGF_Rad", "乒乓历史辐照度"),   EPassResourceKind::Texture2D, "半分辨率 RGBA16F ×2", 0, 8 * 1024 * 1024, true },
        { "HistoryMoments[2]",     LOCTEXT("Res_SVGF_Mom", "乒乓亮度矩与帧长"), EPassResourceKind::Texture2D, "半分辨率 RGBA16F ×2", 0, 8 * 1024 * 1024, true },
        { "DepthNormalHistory[2]", LOCTEXT("Res_SVGF_DN",  "乒乓历史深度法线"), EPassResourceKind::Texture2D, "半分辨率 RGBA32F ×2", 0, 16 * 1024 * 1024, true }
    };
}

FPassMemoryFootprint FSVGFDenoiserPass::GetMemoryFootprint(const FIntPoint& ViewportSize) const
{
    const uint64 HalfW = static_cast<uint64>(std::max(1, ViewportSize.X / 2));
    const uint64 HalfH = static_cast<uint64>(std::max(1, ViewportSize.Y / 2));
    const uint64 HalfPixels = HalfW * HalfH;
    FPassMemoryFootprint FP;
    FP.GpuPersistentBytes = HalfPixels * 8ull * 6ull + GMaxFramesInFlight * sizeof(FDenoiserViewGPU);
    FP.GpuTransientEstBytes = HalfPixels * 8ull * 3ull;
    return FP;
}

bool FSVGFDenoiserPass::Initialize(FDynamicRHI& RHI)
{
    LinearClampSampler  = RHI.CreateSampler({ ESamplerFilter::Linear,  ESamplerAddressMode::ClampToEdge, 1.0f });
    NearestClampSampler = RHI.CreateSampler({ ESamplerFilter::Nearest, ESamplerAddressMode::ClampToEdge, 1.0f });

    auto& SCM = FShaderCompilerManager::Get();
    auto LoadCS = [&](const char* Path, const char* DebugName) -> FRHIComputePipelineStateRef
    {
        auto Out = SCM.CompileShader({ Path, "MainCS", EShaderFrequency::Compute });
        if (!Out.bSuccess) return nullptr;
        auto Shader = RHI.CreateShader(EShaderFrequency::Compute, Out.SpirvBytes, "MainCS", DebugName);
        return Shader ? RHI.CreateComputePipelineState(Shader, DebugName) : nullptr;
    };

    TemporalPSO = LoadCS("/Features/Denoiser/SVGF/SVGFTemporal.usf", "SVGFDenoiser_TemporalPSO");
    AtrousPSO   = LoadCS("/Features/Denoiser/SVGF/SVGFAtrous.usf",   "SVGFDenoiser_AtrousPSO");

    for (uint32 i = 0; i < GMaxFramesInFlight; ++i)
    {
        FRHIBufferDesc UDesc;
        UDesc.SizeBytes = sizeof(FDenoiserViewGPU);
        UDesc.Stride = 16;
        UDesc.Usage = EBufferUsageFlags::StorageBuffer | EBufferUsageFlags::CpuVisible;
        UDesc.DebugName = "SVGFDenoiser_View_" + std::to_string(i);
        ViewBuffers[i] = RHI.CreateBuffer(UDesc, nullptr);
    }

    return LinearClampSampler && NearestClampSampler && TemporalPSO && AtrousPSO;
}

void FSVGFDenoiserPass::ResetHistoryResources()
{
    for (uint32 i = 0; i < 2; ++i)
    {
        HistoryRadiance[i].reset();
        HistoryMoments[i].reset();
        DepthNormalHistory[i].reset();
        bHistoryInitialized[i] = false;
    }
    CachedHalfSize = { 0, 0 };
    HistoryReadIdx = 0;
    bHasHistory = false;
}

void FSVGFDenoiserPass::Shutdown()
{
    ResetHistoryResources();
    for (uint32 i = 0; i < GMaxFramesInFlight; ++i) ViewBuffers[i].reset();
    TemporalPSO.reset();
    AtrousPSO.reset();
    LinearClampSampler.reset();
    NearestClampSampler.reset();
}

bool FSVGFDenoiserPass::EnsureHistoryResources(FDynamicRHI& RHI, uint32 HalfW, uint32 HalfH)
{
    if (CachedHalfSize.X == static_cast<int32>(HalfW) &&
        CachedHalfSize.Y == static_cast<int32>(HalfH) &&
        HistoryRadiance[0] && HistoryMoments[0] && DepthNormalHistory[0])
    {
        return true;
    }
    ResetHistoryResources();
    FRHITextureDesc TexDesc{ HalfW, HalfH, 1, 1, EPixelFormat::R16G16B16A16_SFLOAT, ETextureUsageFlags::Sampled | ETextureUsageFlags::Storage };
    for (uint32 i = 0; i < 2; ++i)
    {
        TexDesc.Format = EPixelFormat::R16G16B16A16_SFLOAT;
        TexDesc.DebugName = "SVGF_RadHist_" + std::to_string(i);
        HistoryRadiance[i] = RHI.CreateTexture2D(TexDesc, nullptr, 0);
        TexDesc.DebugName = "SVGF_MomHist_" + std::to_string(i);
        HistoryMoments[i] = RHI.CreateTexture2D(TexDesc, nullptr, 0);
        TexDesc.Format = EPixelFormat::R32G32B32A32_SFLOAT;
        TexDesc.DebugName = "SVGF_DNHist_" + std::to_string(i);
        DepthNormalHistory[i] = RHI.CreateTexture2D(TexDesc, nullptr, 0);
        bHistoryInitialized[i] = false;
    }
    CachedHalfSize = { static_cast<int32>(HalfW), static_cast<int32>(HalfH) };
    HistoryReadIdx = 0;
    bHasHistory = false;
    return HistoryRadiance[0] && HistoryMoments[0] && DepthNormalHistory[0];
}

FRDGTextureHandle FSVGFDenoiserPass::AddToRDG(
    FRDGBuilder& Builder,
    const FGBufferTargets& GBuffer,
    FRDGTextureHandle RawGIIrradiance,
    const FSceneView& View,
    uint64 FrameIndex,
    bool bUseBayerJitter)
{
    if (!RawGIIrradiance.IsValid() || !GDynamicRHI || !TemporalPSO) return RawGIIrradiance;

    const FRHITextureDesc RawDesc = Builder.GetTextureDesc(RawGIIrradiance);
    const uint32 HalfW = (RawDesc.Width  > 0u) ? RawDesc.Width  : std::max(1u, static_cast<uint32>(std::max(1, View.ViewportSize.X)) / 2u);
    const uint32 HalfH = (RawDesc.Height > 0u) ? RawDesc.Height : std::max(1u, static_cast<uint32>(std::max(1, View.ViewportSize.Y)) / 2u);
    if (!EnsureHistoryResources(*GDynamicRHI, HalfW, HalfH)) return RawGIIrradiance;

    const uint32 PrevIdx = HistoryReadIdx;
    const uint32 CurrIdx = 1u - HistoryReadIdx;
    const bool bUsePrev = bHasHistory && bHistoryInitialized[PrevIdx];
    const uint32 Slot = static_cast<uint32>(FrameIndex % GMaxFramesInFlight);
    FRHIBufferRef ActiveViewBuf = ViewBuffers[Slot];
    FDenoiserViewGPU ViewGPU{ HalfW, HalfH, View.NearZ, 0u };

    FRHITextureDesc HalfDesc{ HalfW, HalfH, 1, 1, EPixelFormat::R16G16B16A16_SFLOAT, ETextureUsageFlags::Sampled | ETextureUsageFlags::Storage };
    FRHITextureDesc VarDesc{ HalfW, HalfH, 1, 1, EPixelFormat::R32_SFLOAT, ETextureUsageFlags::Sampled | ETextureUsageFlags::Storage };
    FRDGTextureHandle Tmp1 = Builder.CreateTexture("SVGF_Tmp1", HalfDesc);
    FRDGTextureHandle Tmp2 = Builder.CreateTexture("SVGF_Tmp2", HalfDesc);
    FRDGTextureHandle OutTex = Builder.CreateTexture("SVGF_DenoisedGI", HalfDesc);
    FRDGTextureHandle Var1 = Builder.CreateTexture("SVGF_Var1", VarDesc);
    FRDGTextureHandle Var2 = Builder.CreateTexture("SVGF_Var2", VarDesc);

    FRDGTextureHandle CurrRadH = Builder.RegisterExternalTexture("SVGF_CurrRad", HistoryRadiance[CurrIdx], bHistoryInitialized[CurrIdx] ? ERHIAccess::SRVCompute : ERHIAccess::Unknown);
    FRDGTextureHandle CurrMomH = Builder.RegisterExternalTexture("SVGF_CurrMom", HistoryMoments[CurrIdx], bHistoryInitialized[CurrIdx] ? ERHIAccess::SRVCompute : ERHIAccess::Unknown);
    FRDGTextureHandle CurrDNH  = Builder.RegisterExternalTexture("SVGF_CurrDN",  DepthNormalHistory[CurrIdx], bHistoryInitialized[CurrIdx] ? ERHIAccess::SRVCompute : ERHIAccess::Unknown);
    Builder.QueueTextureExtraction(CurrRadH, ERHIAccess::SRVCompute);
    Builder.QueueTextureExtraction(CurrMomH, ERHIAccess::SRVCompute);
    Builder.QueueTextureExtraction(CurrDNH,  ERHIAccess::SRVCompute);
    bHistoryInitialized[CurrIdx] = true;

    FRDGTextureHandle PrevRadH, PrevMomH, PrevDNH;
    if (bUsePrev)
    {
        PrevRadH = Builder.RegisterExternalTexture("SVGF_PrevRad", HistoryRadiance[PrevIdx], ERHIAccess::SRVCompute);
        PrevMomH = Builder.RegisterExternalTexture("SVGF_PrevMom", HistoryMoments[PrevIdx], ERHIAccess::SRVCompute);
        PrevDNH  = Builder.RegisterExternalTexture("SVGF_PrevDN",  DepthNormalHistory[PrevIdx], ERHIAccess::SRVCompute);
    }

    const uint32 GroupsX = (HalfW + 7u) / 8u;
    const uint32 GroupsY = (HalfH + 7u) / 8u;

    TArray<FRDGTextureUsage> TempReads = {
        { RawGIIrradiance,      ERHIAccess::SRVCompute },
        { GBuffer.MotionVector, ERHIAccess::SRVCompute },
        { GBuffer.SceneDepth,   ERHIAccess::SRVCompute },
        { GBuffer.GBufferB,     ERHIAccess::SRVCompute }
    };
    if (bUsePrev)
    {
        TempReads.push_back({ PrevRadH, ERHIAccess::SRVCompute });
        TempReads.push_back({ PrevMomH, ERHIAccess::SRVCompute });
        TempReads.push_back({ PrevDNH,  ERHIAccess::SRVCompute });
    }

    Builder.AddPass("SVGF_Temporal", TempReads,
        { { CurrRadH, ERHIAccess::UAVCompute }, { CurrMomH, ERHIAccess::UAVCompute }, { CurrDNH, ERHIAccess::UAVCompute } },
        [this, ActiveViewBuf, ViewGPU, RawGIIrradiance, GBuffer, PrevRadH, PrevMomH, PrevDNH, CurrRadH, CurrMomH, CurrDNH, bUsePrev, FrameIndex, bUseBayerJitter, GroupsX, GroupsY](FRDGPassExecuteContext& Ctx)
    {
        auto& Cmd = Ctx.RHICmdList;
        Cmd.UpdateBuffer(ActiveViewBuf, &ViewGPU, sizeof(ViewGPU));
        Cmd.SetComputePipeline(TemporalPSO);
        const uint32 Fallback = Ctx.GetTexture(RawGIIrradiance)->GetBindlessIndex();
        FSVGFTemporalPC PC{};
        PC.ViewBufIdx         = ActiveViewBuf->GetBindlessIndex();
        PC.RawIdx             = Fallback;
        PC.MotionVecIdx       = Ctx.GetTexture(GBuffer.MotionVector)->GetBindlessIndex();
        PC.DepthIdx           = Ctx.GetTexture(GBuffer.SceneDepth)->GetBindlessIndex();
        PC.GBufferBIdx        = Ctx.GetTexture(GBuffer.GBufferB)->GetBindlessIndex();
        PC.PrevRadIdx         = bUsePrev ? Ctx.GetTexture(PrevRadH)->GetBindlessIndex() : Fallback;
        PC.PrevMomIdx         = bUsePrev ? Ctx.GetTexture(PrevMomH)->GetBindlessIndex() : Fallback;
        PC.PrevDepthNormIdx   = bUsePrev ? Ctx.GetTexture(PrevDNH)->GetBindlessIndex()  : Fallback;
        PC.LinearSamplerIdx   = LinearClampSampler->GetBindlessIndex();
        PC.NearestSamplerIdx  = NearestClampSampler->GetBindlessIndex();
        PC.OutRadUavIdx       = Ctx.GetTexture(CurrRadH)->GetBindlessUAVIndex();
        PC.OutMomUavIdx       = Ctx.GetTexture(CurrMomH)->GetBindlessUAVIndex();
        PC.OutDepthNormUavIdx = Ctx.GetTexture(CurrDNH)->GetBindlessUAVIndex();
        PC.bHasHistory        = bUsePrev ? 1u : 0u;
        PC.Pad0               = static_cast<uint32>(FrameIndex);
        PC.Pad1               = bUseBayerJitter ? 1u : 0u;
        Cmd.SetPushConstants(&PC, sizeof(PC));
        Cmd.Dispatch(GroupsX, GroupsY, 1u);
    });

    auto AddAtrous = [&](const char* Name, FRDGTextureHandle Src, FRDGTextureHandle SrcVar, FRDGTextureHandle Dst, FRDGTextureHandle DstVar, uint32 Step, bool bPrefilter)
    {
        Builder.AddPass(Name,
            { { Src, ERHIAccess::SRVCompute }, { SrcVar, ERHIAccess::SRVCompute }, { CurrDNH, ERHIAccess::SRVCompute } },
            { { Dst, ERHIAccess::UAVCompute }, { DstVar, ERHIAccess::UAVCompute } },
            [this, ActiveViewBuf, Src, SrcVar, CurrDNH, Dst, DstVar, Step, bPrefilter, GroupsX, GroupsY](FRDGPassExecuteContext& Ctx)
        {
            auto& Cmd = Ctx.RHICmdList;
            Cmd.SetComputePipeline(AtrousPSO);
            FSVGFAtrousPC PC{};
            PC.ViewBufIdx            = ActiveViewBuf->GetBindlessIndex();
            PC.SrcRadIdx             = Ctx.GetTexture(Src)->GetBindlessIndex();
            PC.SrcVarIdx             = Ctx.GetTexture(SrcVar)->GetBindlessIndex();
            PC.DepthNormIdx          = Ctx.GetTexture(CurrDNH)->GetBindlessIndex();
            PC.OutRadUavIdx          = Ctx.GetTexture(Dst)->GetBindlessUAVIndex();
            PC.OutVarUavIdx          = Ctx.GetTexture(DstVar)->GetBindlessUAVIndex();
            PC.StepSize              = Step;
            PC.bPrefilterFromMoments = bPrefilter ? 1u : 0u;
            Cmd.SetPushConstants(&PC, sizeof(PC));
            Cmd.Dispatch(GroupsX, GroupsY, 1u);
        });
    };

    AddAtrous("SVGF_Atrous_0", CurrRadH, CurrMomH, Tmp1,   Var1, 1u, true);
    AddAtrous("SVGF_Atrous_1", Tmp1,     Var1,     Tmp2,   Var2, 2u, false);
    AddAtrous("SVGF_Atrous_2", Tmp2,     Var2,     Tmp1,   Var1, 4u, false);
    AddAtrous("SVGF_Atrous_3", Tmp1,     Var1,     OutTex, Var2, 8u, false);

    HistoryReadIdx = CurrIdx;
    bHasHistory = true;
    return OutTex;
}
