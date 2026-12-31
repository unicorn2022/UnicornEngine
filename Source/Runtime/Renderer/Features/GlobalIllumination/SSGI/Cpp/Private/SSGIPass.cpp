#include "SSGIPass.h"
#include "DynamicRHI.h"
#include "ShaderCompiler.h"

namespace
{
    struct FSSGIViewUniformGPU
    {
        float ViewProj[16];      //   0..63
        float InvViewProj[16];   //  64..127
        float PrevViewProj[16];  // 128..191
        float CameraPos[3];      // 192..203
        float NearZ;             // 204..207
        float FarZ;              // 208..211
        uint32 FullW;            // 212..215
        uint32 FullH;            // 216..219
        uint32 HalfW;            // 220..223
        uint32 HalfH;            // 224..227
        uint32 FrameIdx;         // 228..231
        uint32 RaySteps;         // 232..235
        float RayRadiusCm;       // 236..239
        float ThicknessCm;       // 240..243
        uint32 bHasHiZ;          // 244..247
        uint32 bHasPrevColor;    // 248..251
        uint32 Pad;              // 252..255
    };
    static_assert(sizeof(FSSGIViewUniformGPU) == 256, "FSSGIViewUniformGPU must be 256 bytes");

    struct FSSGIRayMarchPC
    {
        uint32 ViewBufIdx;
        uint32 DepthIdx;
        uint32 HiZIdx;
        uint32 GBufferBIdx;
        uint32 PrevColorIdx;
        uint32 NoiseIdx;
        uint32 LinearSamplerIdx;
        uint32 NearestSamplerIdx;
        uint32 OutRawUavIdx;
        uint32 Pad0;
        uint32 Pad1;
        uint32 Pad2;
    };

    struct FSSGITemporalPC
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

    struct FSSGIDenoisePC
    {
        uint32 ViewBufIdx;
        uint32 SrcRadIdx;
        uint32 MomentsIdx;
        uint32 DepthNormIdx;
        uint32 NearestSamplerIdx;
        uint32 OutRadUavIdx;
        uint32 StepSize;
        uint32 Pad;
    };
}

FSSGIPass::FSSGIPass()
{
    Desc.TypeName = "SSGIPass";
    Desc.StageId = "GlobalIllumination";
    Desc.DisplayName = LOCTEXT("Pass_SSGI", "全局光照: 屏幕空间 GI (SSGI+SVGF)");
    Desc.Category = LOCTEXT("Cat_GI", "全局光照");
    Desc.BriefDescription = LOCTEXT("Pass_SSGI_Brief",
        "半分辨率分层光线步进计算屏幕空间近景漫反射反弹与接触遮蔽，结合运动向量时域重投影、方差裁剪及 3 轮 SVGF À-Trous 边缘保持滤波降噪。");
    Desc.Inputs = {
        { "SceneDepth",        LOCTEXT("Pin_Depth", "场景深度 (D32F)"),         LOCTEXT("Pin_Depth_D", "反向 Z 深度"), EPassPinDirection::Input, EPassResourceKind::Texture2D, EPixelFormat::D32_SFLOAT },
        { "HiZPyramid",        LOCTEXT("Pin_HiZ", "Hi-Z 深度金字塔"),           LOCTEXT("Pin_HiZ_D", "可选粗粒度遮挡加速"), EPassPinDirection::Input, EPassResourceKind::Texture2D, EPixelFormat::R32_SFLOAT, 0.5f },
        { "GBuffer_NormalRoughness", LOCTEXT("Pin_GBuffer_NormalRoughness", "法线/粗糙度/清漆 (NormalRoughness)"), LOCTEXT("Pin_GBB_D", "八面体法线与粗糙度"), EPassPinDirection::Input, EPassResourceKind::Texture2D, EPixelFormat::R16G16B16A16_UNORM },
        { "MotionVector",      LOCTEXT("Pin_MV", "运动向量"),                   LOCTEXT("Pin_MV_D", "屏幕空间速度场"), EPassPinDirection::Input, EPassResourceKind::Texture2D, EPixelFormat::R16G16_SFLOAT },
        { "PrevSceneColorHDR", LOCTEXT("Pin_PrevHDR", "上帧光照颜色"),          LOCTEXT("Pin_PrevHDR_D", "用于多弹射能量反馈"), EPassPinDirection::Input, EPassResourceKind::Texture2D, EPixelFormat::R16G16B16A16_SFLOAT }
    };
    Desc.Outputs = {
        { "SSGIIrradiance", LOCTEXT("Pin_SSGI", "SSGI 间接辐照度"), LOCTEXT("Pin_SSGI_D", "RGB=间接光, A=命中置信度"), EPassPinDirection::Output, EPassResourceKind::Texture2D, EPixelFormat::R16G16B16A16_SFLOAT, 0.5f }
    };
    Desc.PrivateResources = {
        { "HistoryRadiance[2]",    LOCTEXT("Res_SSGI_Rad", "乒乓历史辐照度"),     EPassResourceKind::Texture2D, "半分辨率 RGBA16F ×2", 0, 8 * 1024 * 1024, true },
        { "HistoryMoments[2]",     LOCTEXT("Res_SSGI_Mom", "乒乓亮度矩与帧长"),   EPassResourceKind::Texture2D, "半分辨率 RGBA16F ×2", 0, 8 * 1024 * 1024, true },
        { "DepthNormalHistory[2]", LOCTEXT("Res_SSGI_DN",  "乒乓历史深度法线"),   EPassResourceKind::Texture2D, "半分辨率 RGBA16F ×2", 0, 8 * 1024 * 1024, true },
        { "BlueNoiseLUT",          LOCTEXT("Res_SSGI_BN",  "时空低差异噪声 LUT"), EPassResourceKind::Texture2D, "128×128 RGBA8",       0, 64 * 1024, true }
    };
}

FPassMemoryFootprint FSSGIPass::GetMemoryFootprint(const FIntPoint& ViewportSize) const
{
    const uint64 HalfW = static_cast<uint64>(std::max(1, ViewportSize.X / 2));
    const uint64 HalfH = static_cast<uint64>(std::max(1, ViewportSize.Y / 2));
    const uint64 HalfPixels = HalfW * HalfH;
    FPassMemoryFootprint FP;
    FP.CpuPersistentBytes = 0;
    // HistoryRadiance[2] + HistoryMoments[2] + DepthNormalHistory[2] (RGBA16F = 8B/px) + BlueNoise + ViewBuffers
    FP.GpuPersistentBytes = HalfPixels * 8ull * 6ull + 128ull * 128ull * 4ull + GMaxFramesInFlight * sizeof(FSSGIViewUniformGPU);
    // Raw + 2 denoise ping-pong + final output (4 * RGBA16F half-res)
    FP.GpuTransientEstBytes = HalfPixels * 8ull * 4ull;
    return FP;
}

void FSSGIPass::CreateBlueNoiseLUT(FDynamicRHI& RHI)
{
    constexpr uint32 Size = 128;
    TArray<uint8> Pixels(Size * Size * 4);
    // R2 quasi-random low-discrepancy sequence tiled across 128x128 with hash scrambling
    constexpr double G = 1.32471795724474602596;
    constexpr double A1 = 1.0 / G;
    constexpr double A2 = 1.0 / (G * G);
    for (uint32 y = 0; y < Size; ++y)
    {
        for (uint32 x = 0; x < Size; ++x)
        {
            const uint32 Idx = y * Size + x;
            const uint32 Hash = (Idx * 1664525u + 1013904223u) ^ (x * 73856093u) ^ (y * 19349663u);
            const double Jx = std::fmod(0.5 + A1 * double(x + y * Size), 1.0);
            const double Jy = std::fmod(0.5 + A2 * double(x * 7u + y * 13u), 1.0);
            const double Jz = double(Hash & 0xFFu) / 255.0;
            const double Jw = double((Hash >> 8u) & 0xFFu) / 255.0;
            const size_t P = static_cast<size_t>(Idx) * 4;
            Pixels[P + 0] = static_cast<uint8>(std::clamp(Jx * 255.0, 0.0, 255.0));
            Pixels[P + 1] = static_cast<uint8>(std::clamp(Jy * 255.0, 0.0, 255.0));
            Pixels[P + 2] = static_cast<uint8>(std::clamp(Jz * 255.0, 0.0, 255.0));
            Pixels[P + 3] = static_cast<uint8>(std::clamp(Jw * 255.0, 0.0, 255.0));
        }
    }

    FRHITextureDesc D;
    D.Width = Size;
    D.Height = Size;
    D.Depth = 1;
    D.MipLevels = 1;
    D.Format = EPixelFormat::R8G8B8A8_UNORM;
    D.Usage = ETextureUsageFlags::Sampled;
    D.DebugName = "SSGI_BlueNoiseLUT";
    BlueNoiseLUT = RHI.CreateTexture2D(D, Pixels.data(), Pixels.size());
}

bool FSSGIPass::Initialize(FDynamicRHI& RHI)
{
    LinearClampSampler  = RHI.CreateSampler({ ESamplerFilter::Linear,  ESamplerAddressMode::ClampToEdge, 1.0f });
    NearestClampSampler = RHI.CreateSampler({ ESamplerFilter::Nearest, ESamplerAddressMode::ClampToEdge, 1.0f });
    CreateBlueNoiseLUT(RHI);

    auto& SCM = FShaderCompilerManager::Get();
    const auto RayOut  = SCM.CompileShader({ "/Features/GlobalIllumination/SSGI/SSGIRayMarch.usf",     "MainCS", EShaderFrequency::Compute });
    const auto TempOut = SCM.CompileShader({ "/Features/GlobalIllumination/SSGI/SSGITemporal.usf",     "MainCS", EShaderFrequency::Compute });
    const auto DenOut  = SCM.CompileShader({ "/Features/GlobalIllumination/SSGI/SSGISpatialDenoise.usf","MainCS", EShaderFrequency::Compute });
    if (!RayOut.bSuccess || !TempOut.bSuccess || !DenOut.bSuccess)
    {
        return false;
    }

    RayMarchPSO = RHI.CreateComputePipelineState(
        RHI.CreateShader(EShaderFrequency::Compute, RayOut.SpirvBytes, "MainCS", "SSGI_RayMarch_CS"), "SSGI_RayMarch_PSO");
    TemporalPSO = RHI.CreateComputePipelineState(
        RHI.CreateShader(EShaderFrequency::Compute, TempOut.SpirvBytes, "MainCS", "SSGI_Temporal_CS"), "SSGI_Temporal_PSO");
    SpatialDenoisePSO = RHI.CreateComputePipelineState(
        RHI.CreateShader(EShaderFrequency::Compute, DenOut.SpirvBytes, "MainCS", "SSGI_SpatialDenoise_CS"), "SSGI_SpatialDenoise_PSO");

    for (uint32 i = 0; i < GMaxFramesInFlight; ++i)
    {
        ViewBuffers[i] = RHI.CreateBuffer(
            { sizeof(FSSGIViewUniformGPU), sizeof(FSSGIViewUniformGPU),
              EBufferUsageFlags::StorageBuffer | EBufferUsageFlags::CpuVisible,
              FString("SSGI_View_") + std::to_string(i) });
    }

    return LinearClampSampler && NearestClampSampler && BlueNoiseLUT &&
           RayMarchPSO && TemporalPSO && SpatialDenoisePSO && ViewBuffers[0];
}

void FSSGIPass::ResetHistoryResources()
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

void FSSGIPass::Shutdown()
{
    ResetHistoryResources();
    for (uint32 i = 0; i < GMaxFramesInFlight; ++i)
    {
        ViewBuffers[i].reset();
    }
    BlueNoiseLUT.reset();
    SpatialDenoisePSO.reset();
    TemporalPSO.reset();
    RayMarchPSO.reset();
    NearestClampSampler.reset();
    LinearClampSampler.reset();
}

bool FSSGIPass::EnsureHistoryResources(FDynamicRHI& RHI, uint32 HalfW, uint32 HalfH)
{
    if (HistoryRadiance[0] && HistoryRadiance[1] &&
        CachedHalfSize.X == static_cast<int32>(HalfW) &&
        CachedHalfSize.Y == static_cast<int32>(HalfH))
    {
        return true;
    }

    ResetHistoryResources();

    FRHITextureDesc D;
    D.Width = HalfW;
    D.Height = HalfH;
    D.Depth = 1;
    D.MipLevels = 1;
    D.Format = EPixelFormat::R16G16B16A16_SFLOAT;
    D.Usage = ETextureUsageFlags::Sampled | ETextureUsageFlags::Storage;

    for (uint32 i = 0; i < 2; ++i)
    {
        D.DebugName = FString("SSGI_HistoryRadiance_") + std::to_string(i);
        HistoryRadiance[i] = RHI.CreateTexture2D(D);
        D.DebugName = FString("SSGI_HistoryMoments_") + std::to_string(i);
        HistoryMoments[i] = RHI.CreateTexture2D(D);
        D.DebugName = FString("SSGI_DepthNormalHistory_") + std::to_string(i);
        DepthNormalHistory[i] = RHI.CreateTexture2D(D);
        bHistoryInitialized[i] = false;
    }

    CachedHalfSize = { static_cast<int32>(HalfW), static_cast<int32>(HalfH) };
    HistoryReadIdx = 0;
    bHasHistory = false;
    return HistoryRadiance[0] && HistoryRadiance[1] && HistoryMoments[0] && DepthNormalHistory[0];
}

FRDGTextureHandle FSSGIPass::AddToRDG(
    FRDGBuilder& Builder,
    const FGBufferTargets& GBuffer,
    FRDGTextureHandle HiZHandle,
    FRDGTextureHandle PrevSceneColorHDR,
    const FSceneView& View,
    uint64 FrameIndex,
    bool bRunInternalDenoise)
{
    const uint32 FullW = static_cast<uint32>(std::max(1, View.ViewportSize.X));
    const uint32 FullH = static_cast<uint32>(std::max(1, View.ViewportSize.Y));
    const uint32 HalfW = std::max(1u, FullW / 2u);
    const uint32 HalfH = std::max(1u, FullH / 2u);

    const FRHITextureDesc HalfDesc{
        HalfW, HalfH, 1, 1, EPixelFormat::R16G16B16A16_SFLOAT,
        ETextureUsageFlags::Storage | ETextureUsageFlags::Sampled
    };

    FRDGTextureHandle OutSSGI = Builder.CreateTexture("SSGIIrradiance", HalfDesc);
    if (!GDynamicRHI || !RayMarchPSO || !TemporalPSO || !SpatialDenoisePSO)
    {
        return OutSSGI;
    }

    EnsureHistoryResources(*GDynamicRHI, HalfW, HalfH);

    const uint32 PrevIdx = HistoryReadIdx;
    const uint32 CurrIdx = 1u - HistoryReadIdx;
    const bool bUsePrev = bHasHistory && bHistoryInitialized[PrevIdx];

    const uint32 Slot = static_cast<uint32>(FrameIndex % GMaxFramesInFlight);
    FrameSlot = Slot;
    FRHIBufferRef ActiveViewBuf = ViewBuffers[Slot];

    FSSGIViewUniformGPU ViewGPU{};
    std::memcpy(ViewGPU.ViewProj, View.ViewProjMatrix.Data(), sizeof(ViewGPU.ViewProj));
    std::memcpy(ViewGPU.InvViewProj, View.InvViewProjMatrix.Data(), sizeof(ViewGPU.InvViewProj));
    std::memcpy(ViewGPU.PrevViewProj, View.PrevViewProjMatrix.Data(), sizeof(ViewGPU.PrevViewProj));
    ViewGPU.CameraPos[0] = View.CameraPosition.X;
    ViewGPU.CameraPos[1] = View.CameraPosition.Y;
    ViewGPU.CameraPos[2] = View.CameraPosition.Z;
    ViewGPU.NearZ = View.NearZ;
    ViewGPU.FarZ = View.FarZ;
    ViewGPU.FullW = FullW;
    ViewGPU.FullH = FullH;
    ViewGPU.HalfW = HalfW;
    ViewGPU.HalfH = HalfH;
    ViewGPU.FrameIdx = FrameCounter;
    ViewGPU.RaySteps = std::clamp(RaySteps, 4u, 32u);
    ViewGPU.RayRadiusCm = std::max(30.0f, RayRadiusCm);
    ViewGPU.ThicknessCm = std::max(5.0f, ThicknessCm);
    ViewGPU.bHasHiZ = HiZHandle.IsValid() ? 1u : 0u;
    ViewGPU.bHasPrevColor = PrevSceneColorHDR.IsValid() ? 1u : 0u;

    FRDGTextureHandle RawTex = Builder.CreateTexture("SSGI_Raw", HalfDesc);
    FRDGTextureHandle TmpTex1 = Builder.CreateTexture("SSGI_DenoiseTmp1", HalfDesc);
    FRDGTextureHandle TmpTex2 = Builder.CreateTexture("SSGI_DenoiseTmp2", HalfDesc);

    FRDGTextureHandle CurrRadH = Builder.RegisterExternalTexture(
        "SSGI_HistoryRad_Curr", HistoryRadiance[CurrIdx], bHistoryInitialized[CurrIdx] ? ERHIAccess::SRVCompute : ERHIAccess::Unknown);
    FRDGTextureHandle CurrMomH = Builder.RegisterExternalTexture(
        "SSGI_HistoryMom_Curr", HistoryMoments[CurrIdx], bHistoryInitialized[CurrIdx] ? ERHIAccess::SRVCompute : ERHIAccess::Unknown);
    FRDGTextureHandle CurrDNH = Builder.RegisterExternalTexture(
        "SSGI_DepthNorm_Curr", DepthNormalHistory[CurrIdx], bHistoryInitialized[CurrIdx] ? ERHIAccess::SRVCompute : ERHIAccess::Unknown);
    Builder.QueueTextureExtraction(CurrRadH, ERHIAccess::SRVCompute);
    Builder.QueueTextureExtraction(CurrMomH, ERHIAccess::SRVCompute);
    Builder.QueueTextureExtraction(CurrDNH, ERHIAccess::SRVCompute);
    bHistoryInitialized[CurrIdx] = true;

    FRDGTextureHandle PrevRadH;
    FRDGTextureHandle PrevMomH;
    FRDGTextureHandle PrevDNH;
    if (bUsePrev)
    {
        PrevRadH = Builder.RegisterExternalTexture("SSGI_HistoryRad_Prev", HistoryRadiance[PrevIdx], ERHIAccess::SRVCompute);
        PrevMomH = Builder.RegisterExternalTexture("SSGI_HistoryMom_Prev", HistoryMoments[PrevIdx], ERHIAccess::SRVCompute);
        PrevDNH  = Builder.RegisterExternalTexture("SSGI_DepthNorm_Prev",  DepthNormalHistory[PrevIdx], ERHIAccess::SRVCompute);
    }

    const uint32 GroupsX = (HalfW + 7u) / 8u;
    const uint32 GroupsY = (HalfH + 7u) / 8u;

    // Pass 1: Half-res cosine hemisphere ray marching
    TArray<FRDGTextureUsage> RayReads = {
        { GBuffer.SceneDepth, ERHIAccess::SRVCompute },
        { GBuffer.GBufferB,   ERHIAccess::SRVCompute }
    };
    if (HiZHandle.IsValid())         RayReads.push_back({ HiZHandle, ERHIAccess::SRVCompute });
    if (PrevSceneColorHDR.IsValid()) RayReads.push_back({ PrevSceneColorHDR, ERHIAccess::SRVCompute });

    Builder.AddPass("SSGI_RayMarch", RayReads, { { RawTex, ERHIAccess::UAVCompute } },
        [this, ActiveViewBuf, ViewGPU, GBuffer, HiZHandle, PrevSceneColorHDR, RawTex, GroupsX, GroupsY](FRDGPassExecuteContext& Ctx)
    {
        auto& Cmd = Ctx.RHICmdList;
        Cmd.UpdateBuffer(ActiveViewBuf, &ViewGPU, sizeof(ViewGPU));
        Cmd.SetComputePipeline(RayMarchPSO);
        FSSGIRayMarchPC PC{};
        PC.ViewBufIdx        = ActiveViewBuf->GetBindlessIndex();
        PC.DepthIdx          = Ctx.GetTexture(GBuffer.SceneDepth)->GetBindlessIndex();
        PC.HiZIdx            = HiZHandle.IsValid() ? Ctx.GetTexture(HiZHandle)->GetBindlessIndex() : PC.DepthIdx;
        PC.GBufferBIdx       = Ctx.GetTexture(GBuffer.GBufferB)->GetBindlessIndex();
        PC.PrevColorIdx      = PrevSceneColorHDR.IsValid() ? Ctx.GetTexture(PrevSceneColorHDR)->GetBindlessIndex() : PC.GBufferBIdx;
        PC.NoiseIdx          = BlueNoiseLUT->GetBindlessIndex();
        PC.LinearSamplerIdx  = LinearClampSampler->GetBindlessIndex();
        PC.NearestSamplerIdx = NearestClampSampler->GetBindlessIndex();
        PC.OutRawUavIdx      = Ctx.GetTexture(RawTex)->GetBindlessUAVIndex();
        Cmd.SetPushConstants(&PC, sizeof(PC));
        Cmd.Dispatch(GroupsX, GroupsY, 1u);
    });

    if (!bRunInternalDenoise)
    {
        ++FrameCounter;
        return RawTex;
    }

    // Pass 2: Temporal reprojection & variance clamping
    TArray<FRDGTextureUsage> TempReads = {
        { RawTex,               ERHIAccess::SRVCompute },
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
    Builder.AddPass("SSGI_TemporalFilter", TempReads,
        { { CurrRadH, ERHIAccess::UAVCompute }, { CurrMomH, ERHIAccess::UAVCompute }, { CurrDNH, ERHIAccess::UAVCompute } },
        [this, ActiveViewBuf, RawTex, GBuffer, PrevRadH, PrevMomH, PrevDNH, CurrRadH, CurrMomH, CurrDNH, bUsePrev, GroupsX, GroupsY](FRDGPassExecuteContext& Ctx)
    {
        auto& Cmd = Ctx.RHICmdList;
        Cmd.SetComputePipeline(TemporalPSO);
        const uint32 FallbackIdx = Ctx.GetTexture(RawTex)->GetBindlessIndex();
        FSSGITemporalPC PC{};
        PC.ViewBufIdx        = ActiveViewBuf->GetBindlessIndex();
        PC.RawIdx            = FallbackIdx;
        PC.MotionVecIdx      = Ctx.GetTexture(GBuffer.MotionVector)->GetBindlessIndex();
        PC.DepthIdx          = Ctx.GetTexture(GBuffer.SceneDepth)->GetBindlessIndex();
        PC.GBufferBIdx       = Ctx.GetTexture(GBuffer.GBufferB)->GetBindlessIndex();
        PC.PrevRadIdx        = bUsePrev ? Ctx.GetTexture(PrevRadH)->GetBindlessIndex() : FallbackIdx;
        PC.PrevMomIdx        = bUsePrev ? Ctx.GetTexture(PrevMomH)->GetBindlessIndex() : FallbackIdx;
        PC.PrevDepthNormIdx  = bUsePrev ? Ctx.GetTexture(PrevDNH)->GetBindlessIndex()  : FallbackIdx;
        PC.LinearSamplerIdx  = LinearClampSampler->GetBindlessIndex();
        PC.NearestSamplerIdx = NearestClampSampler->GetBindlessIndex();
        PC.OutRadUavIdx      = Ctx.GetTexture(CurrRadH)->GetBindlessUAVIndex();
        PC.OutMomUavIdx      = Ctx.GetTexture(CurrMomH)->GetBindlessUAVIndex();
        PC.OutDepthNormUavIdx= Ctx.GetTexture(CurrDNH)->GetBindlessUAVIndex();
        PC.bHasHistory       = bUsePrev ? 1u : 0u;
        Cmd.SetPushConstants(&PC, sizeof(PC));
        Cmd.Dispatch(GroupsX, GroupsY, 1u);
    });

    // Pass 3..5: 3-iteration SVGF A-Trous edge-avoiding wavelet filter (step = 1, 2, 4)
    auto AddDenoisePass = [&](const char* Name, FRDGTextureHandle Src, FRDGTextureHandle Dst, uint32 StepSize)
    {
        Builder.AddPass(Name,
            { { Src, ERHIAccess::SRVCompute }, { CurrMomH, ERHIAccess::SRVCompute }, { CurrDNH, ERHIAccess::SRVCompute } },
            { { Dst, ERHIAccess::UAVCompute } },
            [this, ActiveViewBuf, Src, CurrMomH, CurrDNH, Dst, StepSize, GroupsX, GroupsY](FRDGPassExecuteContext& Ctx)
        {
            auto& Cmd = Ctx.RHICmdList;
            Cmd.SetComputePipeline(SpatialDenoisePSO);
            FSSGIDenoisePC PC{};
            PC.ViewBufIdx        = ActiveViewBuf->GetBindlessIndex();
            PC.SrcRadIdx         = Ctx.GetTexture(Src)->GetBindlessIndex();
            PC.MomentsIdx        = Ctx.GetTexture(CurrMomH)->GetBindlessIndex();
            PC.DepthNormIdx      = Ctx.GetTexture(CurrDNH)->GetBindlessIndex();
            PC.NearestSamplerIdx = NearestClampSampler->GetBindlessIndex();
            PC.OutRadUavIdx      = Ctx.GetTexture(Dst)->GetBindlessUAVIndex();
            PC.StepSize          = StepSize;
            Cmd.SetPushConstants(&PC, sizeof(PC));
            Cmd.Dispatch(GroupsX, GroupsY, 1u);
        });
    };

    AddDenoisePass("SSGI_SpatialDenoise_0", CurrRadH, TmpTex1, 1u);
    AddDenoisePass("SSGI_SpatialDenoise_1", TmpTex1,  TmpTex2, 2u);
    AddDenoisePass("SSGI_SpatialDenoise_2", TmpTex2,  OutSSGI, 4u);

    HistoryReadIdx = CurrIdx;
    bHasHistory = true;
    ++FrameCounter;
    return OutSSGI;
}
