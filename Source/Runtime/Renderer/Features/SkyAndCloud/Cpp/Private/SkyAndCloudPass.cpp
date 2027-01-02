#include "SkyAndCloudPass.h"
#include "DynamicRHI.h"
#include "ShaderCompiler.h"
#include <cstring>

namespace
{
    struct FSkyAndCloudUniformGPU
    {
        float InvViewProjMatrix[16];
        float CameraPos[4];    // xyz = camera world pos (cm), w = TimeSeconds
        float SunDir[4];       // xyz = direction toward sun, w = SunIntensity
        float SunColor[4];     // rgb = sun color, w = CloudCoverage
        float CloudParams[4];  // x = CloudDensity, y = WindSpeed, z = AerialFogDensity, w = NearZ
        uint32 ViewportSize[2];
        uint32 Pad[2];
    };

    struct FSkyAndCloudPC
    {
        uint32 InputHDRIdx;
        uint32 DepthIdx;
        uint32 OutHDRUavIdx;
        uint32 UniformBufIdx;
        uint32 NearestSamplerIdx;
        uint32 ViewportWidth;
        uint32 ViewportHeight;
        uint32 Pad;
    };
}

FSkyAndCloudPass::FSkyAndCloudPass()
{
    Desc.TypeName = "SkyAndCloudPass";
    Desc.StageId = "SkyAndCloud";
    Desc.DisplayName = LOCTEXT("Pass_SkyCloud", "大气与体积云: 物理散射 + 光线步进云");
    Desc.Category = LOCTEXT("Cat_SkyCloud", "大气与云");
    Desc.BriefDescription = LOCTEXT("Pass_SkyCloud_Brief",
        "对天空像素计算 Rayleigh/Mie 物理大气散射与太阳圆盘，在 1500m-4200m 云层执行 24 步 FBM 体积云光线步进，并对远景几何体叠加轻度空气透视雾。");
    Desc.Inputs = {
        { "CompositeHDR", LOCTEXT("Pin_CompHDR", "合成 HDR 颜色"), LOCTEXT("Pin_CompHDR_D", "含 GI 间接光的线性 HDR 画面"), EPassPinDirection::Input, EPassResourceKind::Texture2D, EPixelFormat::R16G16B16A16_SFLOAT },
        { "SceneDepth",   LOCTEXT("Pin_Depth", "场景深度"),         LOCTEXT("Pin_Depth_D", "Reversed-Z 深度"),             EPassPinDirection::Input, EPassResourceKind::Texture2D, EPixelFormat::D32_SFLOAT }
    };
    Desc.Outputs = {
        { "SkyAndCloudHDR", LOCTEXT("Pin_SkyCloudHDR", "大气与体积云 HDR"), LOCTEXT("Pin_SkyCloudHDR_D", "叠加物理天空、体积云与空气透视后的 HDR"), EPassPinDirection::Output, EPassResourceKind::Texture2D, EPixelFormat::R16G16B16A16_SFLOAT }
    };
    Desc.PrivateResources = {
        { "SkyCloudUniform[2]", LOCTEXT("Res_SkyCloudUBO", "双缓冲大气云常量"), EPassResourceKind::Buffer, "144B ×2", sizeof(FSkyAndCloudUniformGPU) * GMaxFramesInFlight, sizeof(FSkyAndCloudUniformGPU) * GMaxFramesInFlight, true }
    };
}

FPassMemoryFootprint FSkyAndCloudPass::GetMemoryFootprint(const FIntPoint& ViewportSize) const
{
    const uint64 Pixels = static_cast<uint64>(std::max(1, ViewportSize.X)) * static_cast<uint64>(std::max(1, ViewportSize.Y));
    FPassMemoryFootprint FP;
    FP.CpuPersistentBytes = sizeof(FSkyAndCloudUniformGPU) * GMaxFramesInFlight;
    FP.GpuPersistentBytes = sizeof(FSkyAndCloudUniformGPU) * GMaxFramesInFlight;
    FP.GpuTransientEstBytes = Pixels * 8ull; // RGBA16F
    return FP;
}

bool FSkyAndCloudPass::Initialize(FDynamicRHI& RHI)
{
    NearestSampler = RHI.CreateSampler({ ESamplerFilter::Nearest, ESamplerAddressMode::ClampToEdge, 1.0f });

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
            sizeof(FSkyAndCloudUniformGPU),
            16,
            EBufferUsageFlags::StorageBuffer | EBufferUsageFlags::CpuVisible,
            FString("SkyAndCloud_Uniform_") + std::to_string(i)
        });
    }

        {
        auto& SCM = FShaderCompilerManager::Get();
        const auto TrOut = SCM.CompileShader({ "/Features/SkyAndCloud/SkyAtmosphereLUT.usf", "BuildTransmittanceLUTCS", EShaderFrequency::Compute });
        const auto SvOut = SCM.CompileShader({ "/Features/SkyAndCloud/SkyAtmosphereLUT.usf", "BuildSkyViewLUTCS", EShaderFrequency::Compute });
        if (TrOut.bSuccess && SvOut.bSuccess)
        {
            TransmittanceLUTPSO = RHI.CreateComputePipelineState(
                RHI.CreateShader(EShaderFrequency::Compute, TrOut.SpirvBytes, "BuildTransmittanceLUTCS", "Sky_TransmittanceLUTCS"),
                "Sky_TransmittanceLUTPSO");
            SkyViewLUTPSO = RHI.CreateComputePipelineState(
                RHI.CreateShader(EShaderFrequency::Compute, SvOut.SpirvBytes, "BuildSkyViewLUTCS", "Sky_SkyViewLUTCS"),
                "Sky_SkyViewLUTPSO");
        }
    }
    return NearestSampler && SkyCloudPSO && UniformBuffers[0];
}

void FSkyAndCloudPass::Shutdown()
{
    TransmittanceLUTPSO.reset();
    SkyViewLUTPSO.reset();
    for (uint32 i = 0; i < GMaxFramesInFlight; ++i)
    {
        UniformBuffers[i].reset();
    }
    SkyCloudPSO.reset();
    NearestSampler.reset();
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

    FSkyAndCloudUniformGPU U{};
    std::memcpy(U.InvViewProjMatrix, View.InvViewProjMatrix.Data(), sizeof(U.InvViewProjMatrix));
    U.CameraPos[0] = View.CameraPosition.X;
    U.CameraPos[1] = View.CameraPosition.Y;
    U.CameraPos[2] = View.CameraPosition.Z;
    U.CameraPos[3] = View.TimeSeconds;

    const FVector ToSun = Scene.DirectionalLight.bEnabled
        ? (-Scene.DirectionalLight.Direction).GetSafeNormal()
        : FVector(0.28f, 0.34f, 0.90f).GetSafeNormal();
    U.SunDir[0] = ToSun.X;
    U.SunDir[1] = ToSun.Y;
    U.SunDir[2] = ToSun.Z;
    U.SunDir[3] = Scene.DirectionalLight.bEnabled ? Scene.DirectionalLight.Intensity : 0.0f;

    U.SunColor[0] = Scene.DirectionalLight.Color.X;
    U.SunColor[1] = Scene.DirectionalLight.Color.Y;
    U.SunColor[2] = Scene.DirectionalLight.Color.Z;
    U.SunColor[3] = std::clamp(Scene.SkyAtmosphere.CloudCoverage, 0.0f, 1.0f);

    U.CloudParams[0] = std::clamp(Scene.SkyAtmosphere.CloudDensity, 0.0f, 3.0f);
    U.CloudParams[1] = std::clamp(Scene.SkyAtmosphere.WindSpeed, 0.0f, 10.0f);
    U.CloudParams[2] = std::clamp(Scene.SkyAtmosphere.AerialFogDensity, 0.0f, 0.002f);
    U.CloudParams[3] = View.NearZ;

    U.ViewportSize[0] = W;
    U.ViewportSize[1] = H;
    U.Pad[0] = 0;
    U.Pad[1] = 0;

    TArray<FRDGTextureUsage> Reads = {
        { InputHDR,   ERHIAccess::SRVCompute },
        { SceneDepth, ERHIAccess::SRVCompute }
    };
    TArray<FRDGTextureUsage> Writes = {
        { OutHDR, ERHIAccess::UAVCompute }
    };

    Builder.AddPass("SkyAndCloudPass", Reads, Writes,
        [this, InputHDR, SceneDepth, OutHDR, ActiveUniformBuf, U, W, H](FRDGPassExecuteContext& Ctx)
    {
        if (!ActiveUniformBuf) return;
        auto& Cmd = Ctx.RHICmdList;
        Cmd.UpdateBuffer(ActiveUniformBuf, &U, sizeof(U));
        Cmd.SetComputePipeline(SkyCloudPSO);

        FSkyAndCloudPC PC{};
        PC.InputHDRIdx       = Ctx.GetTexture(InputHDR)->GetBindlessIndex();
        PC.DepthIdx          = Ctx.GetTexture(SceneDepth)->GetBindlessIndex();
        PC.OutHDRUavIdx      = Ctx.GetTexture(OutHDR)->GetBindlessUAVIndex();
        PC.UniformBufIdx     = ActiveUniformBuf->GetBindlessIndex();
        PC.NearestSamplerIdx = NearestSampler->GetBindlessIndex();
        PC.ViewportWidth     = W;
        PC.ViewportHeight    = H;
        PC.Pad               = 0;

        Cmd.SetPushConstants(&PC, sizeof(PC));
        Cmd.Dispatch((W + 7u) / 8u, (H + 7u) / 8u, 1u);
    });

    return OutHDR;
}
