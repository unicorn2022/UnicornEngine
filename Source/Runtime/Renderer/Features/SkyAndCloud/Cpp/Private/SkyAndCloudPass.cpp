#include "SkyAndCloudPass.h"
#include "UE59ExtendedGpuTypes.h"
#include "DynamicRHI.h"
#include "ShaderCompiler.h"
#include <cstring>

namespace
{
    struct FSkyLUTPushConstants
    {
        uint32 UniformBufIdx;
        uint32 TransmittanceTexIdx;
        uint32 TransmittanceUavIdx;
        uint32 MultiScatTexIdx;
        uint32 MultiScatUavIdx;
        uint32 SkyViewUavIdx;
        uint32 LinearSamplerIdx;
        uint32 Width;
        uint32 Height;
        uint32 Pad0;
        uint32 Pad1;
        uint32 Pad2;
    };
    static_assert(sizeof(FSkyLUTPushConstants) == 48, "FSkyLUTPushConstants must be 48 bytes");

    struct FSkyAndCloudPC
    {
        uint32 InputHDRIdx;
        uint32 DepthIdx;
        uint32 OutHDRUavIdx;
        uint32 UniformBufIdx;
        uint32 NearestSamplerIdx;
        uint32 LinearSamplerIdx;
        uint32 TransmittanceLUTIdx;
        uint32 SkyViewLUTIdx;
        uint32 AtmUniformBufIdx;
        uint32 ViewportWidth;
        uint32 ViewportHeight;
        uint32 FrameIndex;
    };
    static_assert(sizeof(FSkyAndCloudPC) == 48, "FSkyAndCloudPC must be 48 bytes");
}

FSkyAndCloudPass::FSkyAndCloudPass()
{
    Desc.TypeName = "SkyAndCloudPass";
    Desc.StageId = "SkyAndCloud";
    Desc.DisplayName = LOCTEXT("Pass_SkyCloud", "大气与体积云: UE5.9 Hillaire Multi-LUT + 体积云");
    Desc.Category = LOCTEXT("Cat_SkyCloud", "大气与云");
    Desc.BriefDescription = LOCTEXT("Pass_SkyCloud_Brief",
        "基于 UE5.9 Bruneton/Hillaire Transmittance/MultiScattering/SkyView 三级 LUT 的物理大气散射、深度截断体积云与 ExponentialHeightFog 积分。");
    Desc.Inputs = {
        { "CompositeHDR", LOCTEXT("Pin_CompHDR", "合成 HDR 颜色"), LOCTEXT("Pin_CompHDR_D", "含 GI 间接光的线性 HDR 画面"), EPassPinDirection::Input, EPassResourceKind::Texture2D, EPixelFormat::R16G16B16A16_SFLOAT },
        { "SceneDepth",   LOCTEXT("Pin_Depth", "场景深度"),         LOCTEXT("Pin_Depth_D", "Reversed-Z 深度"),             EPassPinDirection::Input, EPassResourceKind::Texture2D, EPixelFormat::D32_SFLOAT }
    };
    Desc.Outputs = {
        { "SkyAndCloudHDR", LOCTEXT("Pin_SkyCloudHDR", "大气与体积云 HDR"), LOCTEXT("Pin_SkyCloudHDR_D", "叠加物理天空、体积云与高度雾后的 HDR"), EPassPinDirection::Output, EPassResourceKind::Texture2D, EPixelFormat::R16G16B16A16_SFLOAT }
    };
    Desc.PrivateResources = {
        { "SkyCloudUniform[2]",   LOCTEXT("Res_SkyCloudUBO", "双缓冲大气云常量"),     EPassResourceKind::Buffer,    "128B ×2", sizeof(FSkyCloudUniformGPU) * GMaxFramesInFlight, sizeof(FSkyCloudUniformGPU) * GMaxFramesInFlight, true },
        { "SkyAtmosphereLUTs[3]", LOCTEXT("Res_SkyAtmLUTs",  "Hillaire 三级大气 LUT"), EPassResourceKind::Texture2D, "256x64+32x32+192x108 RGBA16F", 0, (TransmittanceW * TransmittanceH + MultiScatSize * MultiScatSize + SkyViewW * SkyViewH) * 8ull, true }
    };
}

FPassMemoryFootprint FSkyAndCloudPass::GetMemoryFootprint(const FIntPoint& ViewportSize) const
{
    const uint64 Pixels = static_cast<uint64>(std::max(1, ViewportSize.X)) * static_cast<uint64>(std::max(1, ViewportSize.Y));
    const uint64 LUTBytes = static_cast<uint64>(TransmittanceW * TransmittanceH + MultiScatSize * MultiScatSize + SkyViewW * SkyViewH) * 8ull;
    const uint64 UBOBytes = (sizeof(FSkyCloudUniformGPU) + sizeof(FSkyAtmosphereLUTUniformGPU)) * GMaxFramesInFlight;
    FPassMemoryFootprint FP;
    FP.CpuPersistentBytes = UBOBytes;
    FP.GpuPersistentBytes = UBOBytes + LUTBytes;
    FP.GpuTransientEstBytes = Pixels * 8ull; // RGBA16F
    return FP;
}

bool FSkyAndCloudPass::Initialize(FDynamicRHI& RHI)
{
    NearestSampler     = RHI.CreateSampler({ ESamplerFilter::Nearest, ESamplerAddressMode::ClampToEdge, 1.0f });
    LinearClampSampler = RHI.CreateSampler({ ESamplerFilter::Linear,  ESamplerAddressMode::ClampToEdge, 1.0f });

    auto& SCM = FShaderCompilerManager::Get();
    const auto Out = SCM.CompileShader({ "/Features/SkyAndCloud/SkyAndCloud.usf", "MainCS", EShaderFrequency::Compute });
    if (!Out.bSuccess)
    {
        return false;
    }

    SkyCloudPSO = RHI.CreateComputePipelineState(
        RHI.CreateShader(EShaderFrequency::Compute, Out.SpirvBytes, "MainCS", "SkyAndCloud_CS"), "SkyAndCloud_PSO");

    for (uint32 i = 0; i < GMaxFramesInFlight; ++i)
    {
        UniformBuffers[i] = RHI.CreateBuffer({
            sizeof(FSkyCloudUniformGPU),
            16,
            EBufferUsageFlags::StorageBuffer | EBufferUsageFlags::CpuVisible,
            FString("SkyAndCloud_Uniform_") + std::to_string(i)
        });
        AtmUniformBuffers[i] = RHI.CreateBuffer({
            sizeof(FSkyAtmosphereLUTUniformGPU),
            16,
            EBufferUsageFlags::StorageBuffer | EBufferUsageFlags::CpuVisible,
            FString("SkyAtmosphere_LUTUniform_") + std::to_string(i)
        });
    }

    const auto TrOut = SCM.CompileShader({ "/Features/SkyAndCloud/SkyAtmosphereLUT.usf", "BuildTransmittanceLUTCS",   EShaderFrequency::Compute });
    const auto MsOut = SCM.CompileShader({ "/Features/SkyAndCloud/SkyAtmosphereLUT.usf", "BuildMultiScatteringLUTCS", EShaderFrequency::Compute });
    const auto SvOut = SCM.CompileShader({ "/Features/SkyAndCloud/SkyAtmosphereLUT.usf", "BuildSkyViewLUTCS",         EShaderFrequency::Compute });
    if (TrOut.bSuccess && MsOut.bSuccess && SvOut.bSuccess)
    {
        TransmittanceLUTPSO = RHI.CreateComputePipelineState(
            RHI.CreateShader(EShaderFrequency::Compute, TrOut.SpirvBytes, "BuildTransmittanceLUTCS", "Sky_TransmittanceLUTCS"),
            "Sky_TransmittanceLUTPSO");
        MultiScatteringLUTPSO = RHI.CreateComputePipelineState(
            RHI.CreateShader(EShaderFrequency::Compute, MsOut.SpirvBytes, "BuildMultiScatteringLUTCS", "Sky_MultiScatteringLUTCS"),
            "Sky_MultiScatteringLUTPSO");
        SkyViewLUTPSO = RHI.CreateComputePipelineState(
            RHI.CreateShader(EShaderFrequency::Compute, SvOut.SpirvBytes, "BuildSkyViewLUTCS", "Sky_SkyViewLUTCS"),
            "Sky_SkyViewLUTPSO");

        const ETextureUsageFlags LUTUsage = ETextureUsageFlags::Sampled | ETextureUsageFlags::Storage;
        TransmittanceLUTTex   = RHI.CreateTexture2D({ TransmittanceW, TransmittanceH, 1, 1, EPixelFormat::R16G16B16A16_SFLOAT, LUTUsage, "SkyAtm_TransmittanceLUT" });
        MultiScatteringLUTTex = RHI.CreateTexture2D({ MultiScatSize,  MultiScatSize,  1, 1, EPixelFormat::R16G16B16A16_SFLOAT, LUTUsage, "SkyAtm_MultiScatteringLUT" });
        SkyViewLUTTex         = RHI.CreateTexture2D({ SkyViewW,       SkyViewH,       1, 1, EPixelFormat::R16G16B16A16_SFLOAT, LUTUsage, "SkyAtm_SkyViewLUT" });
    }
    bStaticLUTsValid = false;
    bSkyViewLUTValid = false;
    return NearestSampler && LinearClampSampler && SkyCloudPSO && UniformBuffers[0] &&
           TransmittanceLUTPSO && MultiScatteringLUTPSO && SkyViewLUTPSO &&
           TransmittanceLUTTex && MultiScatteringLUTTex && SkyViewLUTTex;
}

void FSkyAndCloudPass::Shutdown()
{
    SkyViewLUTTex.reset();
    MultiScatteringLUTTex.reset();
    TransmittanceLUTTex.reset();
    SkyViewLUTPSO.reset();
    MultiScatteringLUTPSO.reset();
    TransmittanceLUTPSO.reset();
    for (uint32 i = 0; i < GMaxFramesInFlight; ++i)
    {
        AtmUniformBuffers[i].reset();
        UniformBuffers[i].reset();
    }
    SkyCloudPSO.reset();
    LinearClampSampler.reset();
    NearestSampler.reset();
    bStaticLUTsValid = false;
    bSkyViewLUTValid = false;
}

FRDGTextureHandle FSkyAndCloudPass::AddToRDG(
    FRDGBuilder& Builder,
    FRDGTextureHandle InputHDR,
    FRDGTextureHandle SceneDepth,
    const FScene& Scene,
    const FSceneView& View,
    uint64 FrameIndex)
{
    if (!SkyCloudPSO || !InputHDR.IsValid() || !Scene.SkyAtmosphere.bEnabled)
    {
        return InputHDR;
    }

    const uint32 W = static_cast<uint32>(std::max(1, View.ViewportSize.X));
    const uint32 H = static_cast<uint32>(std::max(1, View.ViewportSize.Y));

    FRDGTextureHandle OutHDR = Builder.CreateTexture("SkyAndCloudHDR",
        { W, H, 1, 1, EPixelFormat::R16G16B16A16_SFLOAT,
          ETextureUsageFlags::Storage | ETextureUsageFlags::Sampled | ETextureUsageFlags::RenderTarget });

    const uint32 Slot = static_cast<uint32>(FrameIndex % GMaxFramesInFlight);
    FRHIBufferRef ActiveUniformBuf = UniformBuffers[Slot];
    FRHIBufferRef ActiveAtmBuf     = AtmUniformBuffers[Slot];

    const FVector ToSun = Scene.DirectionalLight.bEnabled
        ? (-Scene.DirectionalLight.Direction).GetSafeNormal()
        : FVector(0.28f, 0.34f, 0.90f).GetSafeNormal();
    const float SunInt = Scene.DirectionalLight.bEnabled ? std::max(0.0f, Scene.DirectionalLight.Intensity) : 0.0f;
    const FVector SunCol(Scene.DirectionalLight.Color.X, Scene.DirectionalLight.Color.Y, Scene.DirectionalLight.Color.Z);
    const float CamAltKm = std::clamp(View.CameraPosition.Z * 0.00001f, 0.01f, 80.0f);

    FSkyCloudUniformGPU U{};
    U.InvViewProj.StoreFrom(View.InvViewProjMatrix);
    U.CamPosTime  = { View.CameraPosition.X, View.CameraPosition.Y, View.CameraPosition.Z, View.TimeSeconds };
    U.SunDirInt   = { ToSun.X, ToSun.Y, ToSun.Z, SunInt };
    U.SunColCov   = { SunCol.X, SunCol.Y, SunCol.Z, std::clamp(Scene.SkyAtmosphere.CloudCoverage, 0.0f, 1.0f) };
    U.CloudParams = {
        std::clamp(Scene.SkyAtmosphere.CloudDensity, 0.0f, 3.0f),
        std::clamp(Scene.SkyAtmosphere.WindSpeed, 0.0f, 10.0f),
        std::clamp(Scene.SkyAtmosphere.AerialFogDensity, 0.0f, 0.002f),
        View.NearZ
    };

    FSkyAtmosphereLUTUniformGPU Atm{};
    Atm.SunDir             = { ToSun.X, ToSun.Y, ToSun.Z };
    Atm.BottomRadiusKm     = 6360.0f;
    Atm.RayleighScattering = { 5.802e-3f, 13.558e-3f, 33.1e-3f };
    Atm.TopRadiusKm        = 6460.0f;
    Atm.MieScattering      = { 3.996e-3f, 3.996e-3f, 3.996e-3f };
    Atm.MieAnisotropyG     = 0.80f;
    Atm.OzoneAbsorption    = { 0.650e-3f, 1.881e-3f, 0.085e-3f };
    Atm.CameraAltitudeKm   = CamAltKm;
    Atm.SunColor           = { SunCol.X, SunCol.Y, SunCol.Z };
    Atm.SunIntensity       = SunInt;
    Atm.GroundAlbedo       = { 0.30f, 0.30f, 0.30f };
    Atm.MieExtinctionRatio = 1.11f;
    Atm.TransmittanceWidth = TransmittanceW;
    Atm.TransmittanceHeight= TransmittanceH;
    Atm.SkyViewWidth       = SkyViewW;
    Atm.SkyViewHeight      = SkyViewH;

    const bool bNeedStaticLUTs = !bStaticLUTsValid;
    const bool bNeedSkyViewLUT = bNeedStaticLUTs || !bSkyViewLUTValid ||
        FVector::DotProduct(ToSun, CachedSunDir) < 0.9999f ||
        (SunCol - CachedSunColor).SizeSquared() > 1e-5f ||
        std::abs(SunInt - CachedSunIntensity) > 1e-3f ||
        std::abs(CamAltKm - CachedAltitudeKm) > 0.01f;

    FRDGTextureHandle TransH = Builder.RegisterExternalTexture("SkyAtm_TransmittanceLUT", TransmittanceLUTTex,
        bStaticLUTsValid ? ERHIAccess::SRVCompute : ERHIAccess::Unknown);
    FRDGTextureHandle MSH    = Builder.RegisterExternalTexture("SkyAtm_MultiScatteringLUT", MultiScatteringLUTTex,
        bStaticLUTsValid ? ERHIAccess::SRVCompute : ERHIAccess::Unknown);
    FRDGTextureHandle SkyVH  = Builder.RegisterExternalTexture("SkyAtm_SkyViewLUT", SkyViewLUTTex,
        bSkyViewLUTValid ? ERHIAccess::SRVCompute : ERHIAccess::Unknown);

    if (bNeedStaticLUTs)
    {
        Builder.AddPass("SkyAtm_TransmittanceLUT", {}, { { TransH, ERHIAccess::UAVCompute } },
            [this, ActiveAtmBuf, Atm, TransH](FRDGPassExecuteContext& Ctx)
        {
            auto& Cmd = Ctx.RHICmdList;
            Cmd.UpdateBuffer(ActiveAtmBuf, &Atm, sizeof(Atm));
            Cmd.RHIMemoryBarrier(ERHIAccess::CopyDst, ERHIAccess::SRVCompute);
            FSkyLUTPushConstants LPC{};
            LPC.UniformBufIdx       = ActiveAtmBuf->GetBindlessIndex();
            LPC.TransmittanceUavIdx = Ctx.GetTexture(TransH)->GetBindlessUAVIndex();
            LPC.LinearSamplerIdx    = LinearClampSampler->GetBindlessIndex();
            LPC.Width               = TransmittanceW;
            LPC.Height              = TransmittanceH;
            Cmd.SetComputePipeline(TransmittanceLUTPSO);
            Cmd.SetPushConstants(&LPC, sizeof(LPC));
            Cmd.Dispatch((TransmittanceW + 7u) / 8u, (TransmittanceH + 7u) / 8u, 1u);
        });

        Builder.AddPass("SkyAtm_MultiScatteringLUT",
            { { TransH, ERHIAccess::SRVCompute } },
            { { MSH, ERHIAccess::UAVCompute } },
            [this, ActiveAtmBuf, TransH, MSH](FRDGPassExecuteContext& Ctx)
        {
            auto& Cmd = Ctx.RHICmdList;
            FSkyLUTPushConstants LPC{};
            LPC.UniformBufIdx       = ActiveAtmBuf->GetBindlessIndex();
            LPC.TransmittanceTexIdx = Ctx.GetTexture(TransH)->GetBindlessIndex();
            LPC.MultiScatUavIdx     = Ctx.GetTexture(MSH)->GetBindlessUAVIndex();
            LPC.LinearSamplerIdx    = LinearClampSampler->GetBindlessIndex();
            LPC.Width               = MultiScatSize;
            LPC.Height              = MultiScatSize;
            Cmd.SetComputePipeline(MultiScatteringLUTPSO);
            Cmd.SetPushConstants(&LPC, sizeof(LPC));
            Cmd.Dispatch((MultiScatSize + 7u) / 8u, (MultiScatSize + 7u) / 8u, 1u);
        });
        bStaticLUTsValid = true;
    }

    if (bNeedSkyViewLUT)
    {
        CachedSunDir = ToSun;
        CachedSunColor = SunCol;
        CachedSunIntensity = SunInt;
        CachedAltitudeKm = CamAltKm;
        Builder.AddPass("SkyAtm_SkyViewLUT",
            { { TransH, ERHIAccess::SRVCompute }, { MSH, ERHIAccess::SRVCompute } },
            { { SkyVH, ERHIAccess::UAVCompute } },
            [this, ActiveAtmBuf, Atm, TransH, MSH, SkyVH, bNeedStaticLUTs](FRDGPassExecuteContext& Ctx)
        {
            auto& Cmd = Ctx.RHICmdList;
            if (!bNeedStaticLUTs)
            {
                Cmd.UpdateBuffer(ActiveAtmBuf, &Atm, sizeof(Atm));
                Cmd.RHIMemoryBarrier(ERHIAccess::CopyDst, ERHIAccess::SRVCompute);
            }
            FSkyLUTPushConstants LPC{};
            LPC.UniformBufIdx       = ActiveAtmBuf->GetBindlessIndex();
            LPC.TransmittanceTexIdx = Ctx.GetTexture(TransH)->GetBindlessIndex();
            LPC.MultiScatTexIdx     = Ctx.GetTexture(MSH)->GetBindlessIndex();
            LPC.SkyViewUavIdx       = Ctx.GetTexture(SkyVH)->GetBindlessUAVIndex();
            LPC.LinearSamplerIdx    = LinearClampSampler->GetBindlessIndex();
            LPC.Width               = SkyViewW;
            LPC.Height              = SkyViewH;
            Cmd.SetComputePipeline(SkyViewLUTPSO);
            Cmd.SetPushConstants(&LPC, sizeof(LPC));
            Cmd.Dispatch((SkyViewW + 7u) / 8u, (SkyViewH + 7u) / 8u, 1u);
        });
        bSkyViewLUTValid = true;
    }

    Builder.QueueTextureExtraction(TransH, ERHIAccess::SRVCompute);
    Builder.QueueTextureExtraction(MSH,    ERHIAccess::SRVCompute);
    Builder.QueueTextureExtraction(SkyVH,  ERHIAccess::SRVCompute);

    TArray<FRDGTextureUsage> Reads = {
        { InputHDR,   ERHIAccess::SRVCompute },
        { SceneDepth, ERHIAccess::SRVCompute },
        { TransH,     ERHIAccess::SRVCompute },
        { SkyVH,      ERHIAccess::SRVCompute }
    };
    TArray<FRDGTextureUsage> Writes = {
        { OutHDR, ERHIAccess::UAVCompute }
    };

    const uint32 FrameIdxU = static_cast<uint32>(FrameIndex);
    Builder.AddPass("SkyAndCloudPass", Reads, Writes,
        [this, InputHDR, SceneDepth, TransH, SkyVH, OutHDR, ActiveUniformBuf, ActiveAtmBuf, U, W, H, FrameIdxU](FRDGPassExecuteContext& Ctx)
    {
        if (!ActiveUniformBuf || !ActiveAtmBuf) return;
        auto& Cmd = Ctx.RHICmdList;
        Cmd.UpdateBuffer(ActiveUniformBuf, &U, sizeof(U));
        Cmd.RHIMemoryBarrier(ERHIAccess::CopyDst, ERHIAccess::SRVCompute);
        Cmd.SetComputePipeline(SkyCloudPSO);

        FSkyAndCloudPC PC{};
        PC.InputHDRIdx         = Ctx.GetTexture(InputHDR)->GetBindlessIndex();
        PC.DepthIdx            = Ctx.GetTexture(SceneDepth)->GetBindlessIndex();
        PC.OutHDRUavIdx        = Ctx.GetTexture(OutHDR)->GetBindlessUAVIndex();
        PC.UniformBufIdx       = ActiveUniformBuf->GetBindlessIndex();
        PC.NearestSamplerIdx   = NearestSampler->GetBindlessIndex();
        PC.LinearSamplerIdx    = LinearClampSampler->GetBindlessIndex();
        PC.TransmittanceLUTIdx = Ctx.GetTexture(TransH)->GetBindlessIndex();
        PC.SkyViewLUTIdx       = Ctx.GetTexture(SkyVH)->GetBindlessIndex();
        PC.AtmUniformBufIdx    = ActiveAtmBuf->GetBindlessIndex();
        PC.ViewportWidth       = W;
        PC.ViewportHeight      = H;
        PC.FrameIndex          = FrameIdxU;

        Cmd.SetPushConstants(&PC, sizeof(PC));
        Cmd.Dispatch((W + 7u) / 8u, (H + 7u) / 8u, 1u);
    });

    return OutHDR;
}
