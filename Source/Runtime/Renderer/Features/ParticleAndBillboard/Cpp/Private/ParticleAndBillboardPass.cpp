#include "ParticleAndBillboardPass.h"
#include "DynamicRHI.h"
#include "ShaderCompiler.h"
#include <cstring>

namespace
{
    struct FGPUParticle
    {
        float PosAndSize[4];
        float VelAndAge[4];
        float ColorAndAlpha[4];
        float LifeAndSeed[4];
    };
    static_assert(sizeof(FGPUParticle) == 64, "FGPUParticle must be 64 bytes");

    struct FParticleUniformGPU
    {
        float ViewProjMatrix[16];     // 0..63
        float InvViewProjMatrix[16];  // 64..127
        float CameraPos[4];           // 128..143: xyz = cam pos, w = TimeSec
        float CameraRight[4];         // 144..159: xyz = right, w = DeltaSec
        float CameraUp[4];            // 160..175: xyz = up, w = EmissionScale
        float BoundsMin[4];           // 176..191: xyz = bounds min, w = ParticleSizeScale
        float BoundsMax[4];           // 192..207: xyz = bounds max, w = SoftFadeCm
        uint32 Params[4];             // 208..223: x=ActiveCount, y=MaxParticles, z=bResetInit, w=ViewportW
        float Params2[4];             // 224..239: x=ViewportH(as float), y=SimSpeed, z=NearZ, w=0
    };
    static_assert(sizeof(FParticleUniformGPU) == 240, "FParticleUniformGPU must be 240 bytes");

    struct FParticlePC
    {
        uint32 ParticleBufIdx;
        uint32 UniformBufIdx;
        uint32 DepthTexIdx;
        uint32 NearestSamplerIdx;
    };
}

FParticleAndBillboardPass::FParticleAndBillboardPass()
{
    Desc.TypeName = "ParticleAndBillboardPass";
    Desc.StageId = "ParticleAndBillboard";
    Desc.DisplayName = LOCTEXT("Pass_Particle", "粒子与公告牌: GPU 模拟 + 软粒子混合");
    Desc.Category = LOCTEXT("Cat_Particle", "粒子与公告牌");
    Desc.BriefDescription = LOCTEXT("Pass_Particle_Brief",
        "使用 Compute Shader 驱动 2048 颗持久化 GPU 粒子（上升浮尘/暖金火烬与湍流漂移），并以加法混合的面向相机软粒子公告牌叠加至 HDR 场景。");
    Desc.Inputs = {
        { "SkyAndCloudHDR", LOCTEXT("Pin_SkyCloudHDR", "大气与体积云 HDR"), LOCTEXT("Pin_SkyCloudHDR_D", "待叠加粒子的 HDR 场景颜色"), EPassPinDirection::Input, EPassResourceKind::Texture2D, EPixelFormat::R16G16B16A16_SFLOAT },
        { "SceneDepth",     LOCTEXT("Pin_Depth", "场景深度"),               LOCTEXT("Pin_Depth_D", "用于软粒子深度遮挡与淡出"),     EPassPinDirection::Input, EPassResourceKind::Texture2D, EPixelFormat::D32_SFLOAT }
    };
    Desc.Outputs = {
        { "ParticleHDR", LOCTEXT("Pin_ParticleHDR", "含粒子 HDR 颜色"), LOCTEXT("Pin_ParticleHDR_D", "叠加软粒子公告牌后的 HDR 画面"), EPassPinDirection::Output, EPassResourceKind::Texture2D, EPixelFormat::R16G16B16A16_SFLOAT }
    };
    Desc.PrivateResources = {
        { "GPUParticleBuffer", LOCTEXT("Res_ParticleBuf", "GPU 粒子状态缓冲"), EPassResourceKind::Buffer, "2048 × 64B", 0, MaxParticles * sizeof(FGPUParticle), true },
        { "ParticleUniform[2]", LOCTEXT("Res_ParticleUBO", "双缓冲粒子常量"), EPassResourceKind::Buffer, "240B ×2", sizeof(FParticleUniformGPU) * GMaxFramesInFlight, sizeof(FParticleUniformGPU) * GMaxFramesInFlight, true }
    };
}

FPassMemoryFootprint FParticleAndBillboardPass::GetMemoryFootprint(const FIntPoint& /*ViewportSize*/) const
{
    FPassMemoryFootprint FP;
    FP.CpuPersistentBytes = sizeof(FParticleUniformGPU) * GMaxFramesInFlight;
    FP.GpuPersistentBytes = MaxParticles * sizeof(FGPUParticle) + sizeof(FParticleUniformGPU) * GMaxFramesInFlight;
    FP.GpuTransientEstBytes = 0;
    return FP;
}

bool FParticleAndBillboardPass::Initialize(FDynamicRHI& RHI)
{
    NearestSampler = RHI.CreateSampler({ ESamplerFilter::Nearest, ESamplerAddressMode::ClampToEdge, 1.0f });

    auto& SCM = FShaderCompilerManager::Get();
    const auto SimOut = SCM.CompileShader({ "/Features/ParticleAndBillboard/ParticleSim.usf", "MainCS", EShaderFrequency::Compute });
    const auto VSOut  = SCM.CompileShader({ "/Features/ParticleAndBillboard/ParticleBillboard.usf", "MainVS", EShaderFrequency::Vertex });
    const auto PSOut  = SCM.CompileShader({ "/Features/ParticleAndBillboard/ParticleBillboard.usf", "MainPS", EShaderFrequency::Pixel });
    if (!SimOut.bSuccess || !VSOut.bSuccess || !PSOut.bSuccess)
    {
        return false;
    }

    SimPSO = RHI.CreateComputePipelineState(
        RHI.CreateShader(EShaderFrequency::Compute, SimOut.SpirvBytes, "MainCS", "ParticleSim_CS"), "ParticleSim_PSO");

    FRHIGraphicsPipelineDesc PDesc;
    PDesc.VertexShader = RHI.CreateShader(EShaderFrequency::Vertex, VSOut.SpirvBytes, "MainVS", "ParticleBillboard_VS");
    PDesc.PixelShader  = RHI.CreateShader(EShaderFrequency::Pixel,  PSOut.SpirvBytes, "MainPS", "ParticleBillboard_PS");
    PDesc.ColorAttachmentFormats = { EPixelFormat::R16G16B16A16_SFLOAT };
    PDesc.DepthAttachmentFormat  = EPixelFormat::Unknown;
    PDesc.CullMode = ECullMode::None;
    PDesc.bDepthTestEnable  = false;
    PDesc.bDepthWriteEnable = false;
    PDesc.bAdditiveBlend    = true;
    PDesc.DebugName = "ParticleBillboardPSO";
    BillboardPSO = RHI.CreateGraphicsPipelineState(PDesc);

    ParticleBuffer = RHI.CreateBuffer({
        MaxParticles * sizeof(FGPUParticle),
        sizeof(FGPUParticle),
        EBufferUsageFlags::StorageBuffer,
        "GPU_ParticleBuffer"
    });

    for (uint32 i = 0; i < GMaxFramesInFlight; ++i)
    {
        UniformBuffers[i] = RHI.CreateBuffer({
            sizeof(FParticleUniformGPU),
            16,
            EBufferUsageFlags::StorageBuffer | EBufferUsageFlags::CpuVisible,
            FString("Particle_Uniform_") + std::to_string(i)
        });
    }

    bParticlesInitialized = false;
    LastTimeSeconds = 0.0f;
    return NearestSampler && SimPSO && BillboardPSO && ParticleBuffer && UniformBuffers[0];
}

void FParticleAndBillboardPass::Shutdown()
{
    for (uint32 i = 0; i < GMaxFramesInFlight; ++i)
    {
        UniformBuffers[i].reset();
    }
    ParticleBuffer.reset();
    BillboardPSO.reset();
    SimPSO.reset();
    NearestSampler.reset();
    bParticlesInitialized = false;
}

void FParticleAndBillboardPass::AddToRDG(
    FRDGBuilder& Builder,
    FRDGTextureHandle TargetHDR,
    FRDGTextureHandle SceneDepth,
    const FScene& Scene,
    const FSceneView& View,
    uint64 FrameIndex)
{
    if (!SimPSO || !BillboardPSO || !ParticleBuffer || !TargetHDR.IsValid())
    {
        return;
    }

    const uint32 ActiveCount = std::clamp(ActiveParticleCount, 0u, MaxParticles);
    if (ActiveCount == 0u)
    {
        return;
    }

    const uint32 W = static_cast<uint32>(std::max(1, View.ViewportSize.X));
    const uint32 H = static_cast<uint32>(std::max(1, View.ViewportSize.Y));
    const float DeltaSec = bParticlesInitialized
        ? std::clamp(View.TimeSeconds - LastTimeSeconds, 0.0f, 0.05f)
        : 0.016f;
    const bool bResetInit = !bParticlesInitialized;
    LastTimeSeconds = View.TimeSeconds;
    bParticlesInitialized = true;

    const uint32 Slot = static_cast<uint32>(FrameIndex % GMaxFramesInFlight);
    FRHIBufferRef ActiveUniformBuf = UniformBuffers[Slot];

    // Spawn box derived from scene bounds (clamped nicely around central atrium)
    FVector BMin(-600.0f, -600.0f, 40.0f);
    FVector BMax( 600.0f,  600.0f, 680.0f);
    if (Scene.SceneBounds.bIsValid)
    {
        const FVector Center = (Scene.SceneBounds.Min + Scene.SceneBounds.Max) * 0.5f;
        const FVector Half = (Scene.SceneBounds.Max - Scene.SceneBounds.Min) * 0.5f;
        const float SpanX = std::min(Half.X * 0.65f, 800.0f);
        const float SpanY = std::min(Half.Y * 0.72f, 1100.0f);
        const float MinZ = Scene.SceneBounds.Min.Z + 30.0f;
        const float MaxZ = std::min(Scene.SceneBounds.Max.Z - 40.0f, MinZ + 780.0f);
        BMin = FVector(Center.X - SpanX, Center.Y - SpanY, MinZ);
        BMax = FVector(Center.X + SpanX, Center.Y + SpanY, std::max(MinZ + 100.0f, MaxZ));
    }

    FParticleUniformGPU U{};
    std::memcpy(U.ViewProjMatrix, View.ViewProjMatrix.Data(), sizeof(U.ViewProjMatrix));
    std::memcpy(U.InvViewProjMatrix, View.InvViewProjMatrix.Data(), sizeof(U.InvViewProjMatrix));
    U.CameraPos[0] = View.CameraPosition.X;
    U.CameraPos[1] = View.CameraPosition.Y;
    U.CameraPos[2] = View.CameraPosition.Z;
    U.CameraPos[3] = View.TimeSeconds;

    // Extract camera Right (row 0) and TrueUp (row 1) from column-major ViewMatrix
    U.CameraRight[0] = View.ViewMatrix.M[0][0];
    U.CameraRight[1] = View.ViewMatrix.M[1][0];
    U.CameraRight[2] = View.ViewMatrix.M[2][0];
    U.CameraRight[3] = DeltaSec;

    U.CameraUp[0] = View.ViewMatrix.M[0][1];
    U.CameraUp[1] = View.ViewMatrix.M[1][1];
    U.CameraUp[2] = View.ViewMatrix.M[2][1];
    U.CameraUp[3] = std::max(0.0f, EmissionScale);

    U.BoundsMin[0] = BMin.X;
    U.BoundsMin[1] = BMin.Y;
    U.BoundsMin[2] = BMin.Z;
    U.BoundsMin[3] = std::max(0.1f, ParticleSizeScale);

    U.BoundsMax[0] = BMax.X;
    U.BoundsMax[1] = BMax.Y;
    U.BoundsMax[2] = BMax.Z;
    U.BoundsMax[3] = std::max(1.0f, SoftFadeCm);

    U.Params[0] = ActiveCount;
    U.Params[1] = MaxParticles;
    U.Params[2] = bResetInit ? 1u : 0u;
    U.Params[3] = W;

    U.Params2[0] = static_cast<float>(H);
    U.Params2[1] = std::clamp(SimulationSpeed, 0.0f, 5.0f);
    U.Params2[2] = View.NearZ;
    U.Params2[3] = 0.0f;

    // Pass 1: GPU Compute particle simulation
    Builder.AddPass("Particle_Simulate", {}, {},
        [this, ActiveUniformBuf, U, ActiveCount, bResetInit](FRDGPassExecuteContext& Ctx)
    {
        if (!ActiveUniformBuf || !ParticleBuffer) return;
        auto& Cmd = Ctx.RHICmdList;
        Cmd.UpdateBuffer(ActiveUniformBuf, &U, sizeof(U));
        Cmd.TransitionBuffer(ParticleBuffer, bResetInit ? ERHIAccess::Unknown : ERHIAccess::SRVGraphics, ERHIAccess::UAVCompute);
        Cmd.SetComputePipeline(SimPSO);

        FParticlePC PC{};
        PC.ParticleBufIdx    = ParticleBuffer->GetBindlessIndex();
        PC.UniformBufIdx     = ActiveUniformBuf->GetBindlessIndex();
        PC.DepthTexIdx       = 0u;
        PC.NearestSamplerIdx = 0u;
        Cmd.SetPushConstants(&PC, sizeof(PC));
        Cmd.Dispatch((ActiveCount + 63u) / 64u, 1u, 1u);
        Cmd.TransitionBuffer(ParticleBuffer, ERHIAccess::UAVCompute, ERHIAccess::SRVGraphics);
    }, /*bNeverCull=*/true);

    // Pass 2: Soft additive billboard rendering over HDR scene color
    TArray<FRDGTextureUsage> Reads = { { SceneDepth, ERHIAccess::SRVGraphics } };
    TArray<FRDGTextureUsage> Writes = { { TargetHDR, ERHIAccess::RTV } };

    Builder.AddPass("Particle_RenderBillboards", Reads, Writes,
        [this, TargetHDR, SceneDepth, ActiveUniformBuf, ActiveCount, W, H](FRDGPassExecuteContext& Ctx)
    {
        if (!ActiveUniformBuf || !ParticleBuffer || !BillboardPSO) return;
        auto& Cmd = Ctx.RHICmdList;
        FRHIRenderingInfo Info;
        Info.RenderArea = { static_cast<int32>(W), static_cast<int32>(H) };
        Info.ColorAttachments = {
            { Ctx.GetTexture(TargetHDR), ELoadOp::Load, EStoreOp::Store, FLinearColor(0, 0, 0, 1) }
        };
        Cmd.BeginRendering(Info);
        Cmd.SetViewport(0.0f, 0.0f, static_cast<float>(W), static_cast<float>(H));
        Cmd.SetScissor(0, 0, W, H);
        Cmd.SetGraphicsPipeline(BillboardPSO);

        FParticlePC PC{};
        PC.ParticleBufIdx    = ParticleBuffer->GetBindlessIndex();
        PC.UniformBufIdx     = ActiveUniformBuf->GetBindlessIndex();
        PC.DepthTexIdx       = Ctx.GetTexture(SceneDepth)->GetBindlessIndex();
        PC.NearestSamplerIdx = NearestSampler->GetBindlessIndex();
        Cmd.SetPushConstants(&PC, sizeof(PC));
        Cmd.Draw(6u, ActiveCount, 0u, 0u);
        Cmd.EndRendering();
    });
}
