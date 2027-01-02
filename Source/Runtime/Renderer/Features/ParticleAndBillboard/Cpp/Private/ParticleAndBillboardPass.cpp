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

    struct FGPUEmitter
    {
        float BoundsMinAndEmit[4];  // 0..15: xyz = min, w = emission scale
        float BoundsMaxAndSize[4];  // 16..31: xyz = max, w = size scale
        float ColorAAndSpeed[4];    // 32..47: rgb = ColorA, w = sim speed
        float ColorBAndFade[4];     // 48..63: rgb = ColorB, w = soft fade cm
        uint32 RangeAndStyle[4];    // 64..79: x = StartParticle, y = EndParticle, z = Style, w = Pad
    };
    static_assert(sizeof(FGPUEmitter) == 80, "FGPUEmitter must be 80 bytes");

    struct FGPUBillboard
    {
        float PosAndSizeX[4];       // 0..15: xyz = world pos, w = width cm
        float ColorAndInt[4];       // 16..31: rgb = tint, w = intensity
        float StyleAndSizeY[4];     // 32..47: x = style, y = height cm, z = soft fade cm, w = time
        float Pad[4];               // 48..63
    };
    static_assert(sizeof(FGPUBillboard) == 64, "FGPUBillboard must be 64 bytes");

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
        float Params2[4];             // 224..239: x=ViewportH, y=SimSpeed, z=NearZ, w=0
    };
    static_assert(sizeof(FParticleUniformGPU) == 240, "FParticleUniformGPU must be 240 bytes");

    struct FParticlePC
    {
        uint32 Buffer0Idx;
        uint32 UniformBufIdx;
        uint32 Arg2;
        uint32 Arg3;
    };
}

FParticleSimulationPass::FParticleSimulationPass()
{
    Desc.TypeName = "ParticleSimulationPass";
    Desc.StageId = "ParticleSimulation";
    Desc.DisplayName = LOCTEXT("Pass_ParticleSim", "GPU 粒子仿真 (AsyncCompute)");
    Desc.Category = LOCTEXT("Cat_Particle", "粒子与公告牌");
    Desc.BriefDescription = LOCTEXT("Pass_ParticleSim_Brief",
        "与粒子渲染解耦的独立 AsyncCompute 粒子物理仿真阶段，更新 GPUParticleBuffer 供 ParticleAndBillboard 阶段消费。");
    Desc.Outputs = {
        { "ParticleBuffer", LOCTEXT("Pin_ParticleBuf", "GPU 粒子状态缓冲"), LOCTEXT("Pin_ParticleBuf_D", "16384 × 64B"), EPassPinDirection::Output, EPassResourceKind::Buffer }
    };
}

FPassMemoryFootprint FParticleSimulationPass::GetMemoryFootprint(const FIntPoint& /*ViewportSize*/) const
{
    FPassMemoryFootprint FP{};
    FP.GpuPersistentBytes =
        FParticleAndBillboardPass::MaxParticles * sizeof(FGPUParticle) +
        FParticleAndBillboardPass::MaxEmitters * sizeof(FGPUEmitter) * GMaxFramesInFlight;
    return FP;
}

FParticleAndBillboardPass::FParticleAndBillboardPass()
{
    Desc.TypeName = "ParticleAndBillboardPass";
    Desc.StageId = "ParticleAndBillboard";
    Desc.DisplayName = LOCTEXT("Pass_Particle", "粒子与公告牌绘制: 软公告牌与拖尾");
    Desc.Category = LOCTEXT("Cat_Particle", "粒子与公告牌");
    Desc.BriefDescription = LOCTEXT("Pass_Particle_Brief",
        "消费 ParticleSimulation 阶段更新的 GPUParticleBuffer 执行软粒子公告牌绘制，并渲染场景中的独立 Billboard 与 Ribbon 拖尾节点。");
    Desc.Inputs = {
        { "SkyAndCloudHDR", LOCTEXT("Pin_SkyCloudHDR", "场景 HDR"),          LOCTEXT("Pin_SkyCloudHDR_D", "待叠加粒子的 HDR 场景颜色"), EPassPinDirection::Input, EPassResourceKind::Texture2D, EPixelFormat::R16G16B16A16_SFLOAT },
        { "SceneDepth",     LOCTEXT("Pin_Depth", "场景深度"),                LOCTEXT("Pin_Depth_D", "用于软粒子深度遮挡与淡出"),     EPassPinDirection::Input, EPassResourceKind::Texture2D, EPixelFormat::D32_SFLOAT },
        { "ParticleBuffer", LOCTEXT("Pin_ParticleBuf", "GPU 粒子状态缓冲"),  LOCTEXT("Pin_ParticleBuf_D", "可选粒子仿真输出"), EPassPinDirection::Input, EPassResourceKind::Buffer, EPixelFormat::Unknown, 1.0f, true }
    };
    Desc.Outputs = {
        { "ParticleHDR", LOCTEXT("Pin_ParticleHDR", "含粒子与公告牌 HDR"), LOCTEXT("Pin_ParticleHDR_D", "叠加粒子与公告牌后的 HDR 画面"), EPassPinDirection::Output, EPassResourceKind::Texture2D, EPixelFormat::R16G16B16A16_SFLOAT }
    };
    Desc.PrivateResources = {
        { "BillboardBuffer[2]", LOCTEXT("Res_BillboardBuf", "双缓冲公告牌列表"), EPassResourceKind::Buffer, "512 × 64B ×2", 0, MaxBillboards * sizeof(FGPUBillboard) * GMaxFramesInFlight, true }
    };
}

FPassMemoryFootprint FParticleAndBillboardPass::GetMemoryFootprint(const FIntPoint& /*ViewportSize*/) const
{
    FPassMemoryFootprint FP;
    FP.CpuPersistentBytes = sizeof(FParticleUniformGPU) * GMaxFramesInFlight;
    FP.GpuPersistentBytes =
        (sizeof(FParticleUniformGPU) + MaxBillboards * sizeof(FGPUBillboard)) * GMaxFramesInFlight;
    FP.GpuTransientEstBytes = 0;
    return FP;
}

bool FParticleAndBillboardPass::Initialize(FDynamicRHI& RHI)
{
    NearestSampler = RHI.CreateSampler({ ESamplerFilter::Nearest, ESamplerAddressMode::ClampToEdge, 1.0f });

    auto& SCM = FShaderCompilerManager::Get();
    const auto SimOut  = SCM.CompileShader({ "/Features/ParticleAndBillboard/ParticleSim.usf", "MainCS", EShaderFrequency::Compute });
    const auto VSOut   = SCM.CompileShader({ "/Features/ParticleAndBillboard/ParticleBillboard.usf", "MainVS", EShaderFrequency::Vertex });
    const auto PSOut   = SCM.CompileShader({ "/Features/ParticleAndBillboard/ParticleBillboard.usf", "MainPS", EShaderFrequency::Pixel });
    const auto BBVSOut = SCM.CompileShader({ "/Features/ParticleAndBillboard/StandaloneBillboard.usf", "MainVS", EShaderFrequency::Vertex });
    const auto BBPSOut = SCM.CompileShader({ "/Features/ParticleAndBillboard/StandaloneBillboard.usf", "MainPS", EShaderFrequency::Pixel });
    if (!SimOut.bSuccess || !VSOut.bSuccess || !PSOut.bSuccess || !BBVSOut.bSuccess || !BBPSOut.bSuccess)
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

    FRHIGraphicsPipelineDesc BBDesc = PDesc;
    BBDesc.VertexShader = RHI.CreateShader(EShaderFrequency::Vertex, BBVSOut.SpirvBytes, "MainVS", "StandaloneBillboard_VS");
    BBDesc.PixelShader  = RHI.CreateShader(EShaderFrequency::Pixel,  BBPSOut.SpirvBytes, "MainPS", "StandaloneBillboard_PS");
    BBDesc.DebugName = "StandaloneBillboardPSO";
    StandaloneBillboardPSO = RHI.CreateGraphicsPipelineState(BBDesc);

    ParticleBuffer = RHI.CreateBuffer({
        MaxParticles * sizeof(FGPUParticle),
        sizeof(FGPUParticle),
        EBufferUsageFlags::StorageBuffer,
        "GPU_ParticleBuffer"
    });

    for (uint32 i = 0; i < GMaxFramesInFlight; ++i)
    {
        UniformBuffers[i] = RHI.CreateBuffer({
            sizeof(FParticleUniformGPU), 16,
            EBufferUsageFlags::StorageBuffer | EBufferUsageFlags::CpuVisible,
            FString("Particle_Uniform_") + std::to_string(i)
        });
        EmitterBuffers[i] = RHI.CreateBuffer({
            MaxEmitters * sizeof(FGPUEmitter), sizeof(FGPUEmitter),
            EBufferUsageFlags::StorageBuffer | EBufferUsageFlags::CpuVisible,
            FString("Particle_Emitters_") + std::to_string(i)
        });
        BillboardBuffers[i] = RHI.CreateBuffer({
            MaxBillboards * sizeof(FGPUBillboard), sizeof(FGPUBillboard),
            EBufferUsageFlags::StorageBuffer | EBufferUsageFlags::CpuVisible,
            FString("Standalone_Billboards_") + std::to_string(i)
        });
    }

    bParticlesInitialized = false;
    LastTimeSeconds = 0.0f;
    return NearestSampler && SimPSO && BillboardPSO && StandaloneBillboardPSO && ParticleBuffer && UniformBuffers[0];
}

void FParticleAndBillboardPass::Shutdown()
{
    for (uint32 i = 0; i < GMaxFramesInFlight; ++i)
    {
        BillboardBuffers[i].reset();
        EmitterBuffers[i].reset();
        UniformBuffers[i].reset();
    }
    ParticleBuffer.reset();
    StandaloneBillboardPSO.reset();
    BillboardPSO.reset();
    SimPSO.reset();
    NearestSampler.reset();
    bParticlesInitialized = false;
}

FParticleSimFrameData FParticleAndBillboardPass::AddSimulationToRDG(
    FRDGBuilder& Builder,
    const FScene& Scene,
    const FSceneView& View,
    uint64 FrameIndex,
    ERHIQueueType QueueType)
{
    FParticleSimFrameData Out{};
    if (!SimPSO || !ParticleBuffer)
    {
        return Out;
    }

    const uint32 W = static_cast<uint32>(std::max(1, View.ViewportSize.X));
    const uint32 H = static_cast<uint32>(std::max(1, View.ViewportSize.Y));
    const uint32 Slot = static_cast<uint32>(FrameIndex % GMaxFramesInFlight);
    FRHIBufferRef ActiveUniformBuf = UniformBuffers[Slot];
    FRHIBufferRef ActiveEmitterBuf = EmitterBuffers[Slot];
    const uint32 EmitterCount = static_cast<uint32>(std::min<size_t>(Scene.ParticleEmitters.size(), MaxEmitters));
    if (EmitterCount == 0u || !ActiveUniformBuf || !ActiveEmitterBuf)
    {
        return Out;
    }

    uint32 TotalParticles = 0u;
    float AvgFade = 35.0f;
    TArray<FGPUEmitter> PackedEmitters(EmitterCount);
    uint32 RawTotal = 0u;
    for (uint32 i = 0; i < EmitterCount; ++i) RawTotal += Scene.ParticleEmitters[i].ActiveParticleCount;
    const float BudgetScale = (RawTotal > MaxParticles && RawTotal > 0u)
        ? (static_cast<float>(MaxParticles) / static_cast<float>(RawTotal))
        : 1.0f;

    float SumFade = 0.0f;
    uint32 Cursor = 0u;
    for (uint32 i = 0; i < EmitterCount; ++i)
    {
        const auto& E = Scene.ParticleEmitters[i];
        uint32 AllocCount = (i + 1u == EmitterCount && RawTotal > MaxParticles)
            ? (MaxParticles - Cursor)
            : static_cast<uint32>(std::round(static_cast<float>(E.ActiveParticleCount) * BudgetScale));
        if (Cursor + AllocCount > MaxParticles) AllocCount = MaxParticles - Cursor;
        const uint32 StartIdx = Cursor;
        const uint32 EndIdx   = Cursor + AllocCount;
        Cursor = EndIdx;
        SumFade += E.SoftFadeCm;

        const FVector BMin = E.WorldPosition - E.SpawnExtent;
        const FVector BMax = E.WorldPosition + E.SpawnExtent;
        PackedEmitters[i].BoundsMinAndEmit[0] = BMin.X;
        PackedEmitters[i].BoundsMinAndEmit[1] = BMin.Y;
        PackedEmitters[i].BoundsMinAndEmit[2] = BMin.Z;
        float BurstScale = 1.0f;
        if (E.bBurst)
        {
            const float Dur = std::max(0.05f, E.BurstDurationSec);
            BurstScale = (E.BurstTimeSec <= Dur) ? (1.0f - E.BurstTimeSec / Dur) * 3.5f : 0.0f;
        }
        const float EffectiveEmit = E.EmissionScale * BurstScale;
        PackedEmitters[i].BoundsMinAndEmit[3] = EffectiveEmit;
        PackedEmitters[i].BoundsMaxAndSize[0] = BMax.X;
        PackedEmitters[i].BoundsMaxAndSize[1] = BMax.Y;
        PackedEmitters[i].BoundsMaxAndSize[2] = BMax.Z;
        PackedEmitters[i].BoundsMaxAndSize[3] = std::max(0.1f, E.ParticleSizeScale);
        PackedEmitters[i].ColorAAndSpeed[0] = E.ColorA.X;
        PackedEmitters[i].ColorAAndSpeed[1] = E.ColorA.Y;
        PackedEmitters[i].ColorAAndSpeed[2] = E.ColorA.Z;
        PackedEmitters[i].ColorAAndSpeed[3] = std::clamp(E.SimulationSpeed, 0.0f, 5.0f);
        PackedEmitters[i].ColorBAndFade[0] = E.ColorB.X;
        PackedEmitters[i].ColorBAndFade[1] = E.ColorB.Y;
        PackedEmitters[i].ColorBAndFade[2] = E.ColorB.Z;
        PackedEmitters[i].ColorBAndFade[3] = std::max(1.0f, E.SoftFadeCm);
        PackedEmitters[i].RangeAndStyle[0] = StartIdx;
        PackedEmitters[i].RangeAndStyle[1] = EndIdx;
        PackedEmitters[i].RangeAndStyle[2] = static_cast<uint32>(E.Style);
        PackedEmitters[i].RangeAndStyle[3] = 0u;
    }
    TotalParticles = Cursor;
    AvgFade = SumFade / static_cast<float>(EmitterCount);
    const uint32 ActiveCount = std::min(TotalParticles, MaxParticles);
    if (ActiveCount == 0u)
    {
        return Out;
    }

    const float DeltaSec = bParticlesInitialized
        ? std::clamp(View.TimeSeconds - LastTimeSeconds, 0.0f, 0.05f)
        : 0.016f;
    const bool bResetInit = !bParticlesInitialized;
    LastTimeSeconds = View.TimeSeconds;
    bParticlesInitialized = true;

    FParticleUniformGPU U{};
    std::memcpy(U.ViewProjMatrix, View.ViewProjMatrix.Data(), sizeof(U.ViewProjMatrix));
    std::memcpy(U.InvViewProjMatrix, View.InvViewProjMatrix.Data(), sizeof(U.InvViewProjMatrix));
    U.CameraPos[0] = View.CameraPosition.X;
    U.CameraPos[1] = View.CameraPosition.Y;
    U.CameraPos[2] = View.CameraPosition.Z;
    U.CameraPos[3] = View.TimeSeconds;
    U.CameraRight[0] = View.ViewMatrix.M[0][0];
    U.CameraRight[1] = View.ViewMatrix.M[1][0];
    U.CameraRight[2] = View.ViewMatrix.M[2][0];
    U.CameraRight[3] = DeltaSec;
    U.CameraUp[0] = View.ViewMatrix.M[0][1];
    U.CameraUp[1] = View.ViewMatrix.M[1][1];
    U.CameraUp[2] = View.ViewMatrix.M[2][1];
    U.CameraUp[3] = 1.0f;
    U.BoundsMin[0] = PackedEmitters[0].BoundsMinAndEmit[0];
    U.BoundsMin[1] = PackedEmitters[0].BoundsMinAndEmit[1];
    U.BoundsMin[2] = PackedEmitters[0].BoundsMinAndEmit[2];
    U.BoundsMin[3] = 1.0f;
    U.BoundsMax[0] = PackedEmitters[0].BoundsMaxAndSize[0];
    U.BoundsMax[1] = PackedEmitters[0].BoundsMaxAndSize[1];
    U.BoundsMax[2] = PackedEmitters[0].BoundsMaxAndSize[2];
    U.BoundsMax[3] = std::max(1.0f, AvgFade);
    U.Params[0] = ActiveCount;
    U.Params[1] = MaxParticles;
    U.Params[2] = bResetInit ? 1u : 0u;
    U.Params[3] = W;
    U.Params2[0] = static_cast<float>(H);
    U.Params2[1] = 1.0f;
    U.Params2[2] = View.NearZ;
    U.Params2[3] = 0.0f;

    FRDGBufferHandle ParticleBufH = Builder.RegisterExternalBuffer(
        "Particle_StateBuffer", ParticleBuffer, bResetInit ? ERHIAccess::Unknown : ERHIAccess::SRVGraphics);
    Builder.QueueBufferExtraction(ParticleBufH, ERHIAccess::SRVGraphics);

    FRDGBuilder::FRDGStageScope StageScope(Builder, "ParticleSimulation", QueueType);
    Builder.AddPass("Particle_Simulate", {}, {}, {}, { { ParticleBufH, ERHIAccess::UAVCompute } },
        [this, ActiveUniformBuf, ActiveEmitterBuf, PackedEmitters = std::move(PackedEmitters), U, ActiveCount, EmitterCount](FRDGPassExecuteContext& Ctx)
    {
        if (!ActiveUniformBuf || !ActiveEmitterBuf || !ParticleBuffer) return;
        auto& Cmd = Ctx.RHICmdList;
        Cmd.UpdateBuffer(ActiveUniformBuf, &U, sizeof(U));
        Cmd.UpdateBuffer(ActiveEmitterBuf, PackedEmitters.data(), static_cast<uint64>(EmitterCount) * sizeof(FGPUEmitter));
        Cmd.SetComputePipeline(SimPSO);

        FParticlePC PC{};
        PC.Buffer0Idx    = ParticleBuffer->GetBindlessIndex();
        PC.UniformBufIdx = ActiveUniformBuf->GetBindlessIndex();
        PC.Arg2          = ActiveEmitterBuf->GetBindlessIndex();
        PC.Arg3          = EmitterCount;
        Cmd.SetPushConstants(&PC, sizeof(PC));
        Cmd.Dispatch((ActiveCount + 63u) / 64u, 1u, 1u);
    }, /*bNeverCull=*/true);

    Out.ParticleBufH = ParticleBufH;
    Out.ActiveUniformBuf = ActiveUniformBuf;
    Out.ActiveCount = ActiveCount;
    Out.bValid = true;
    return Out;
}

void FParticleAndBillboardPass::AddRenderToRDG(
    FRDGBuilder& Builder,
    FRDGTextureHandle TargetHDR,
    FRDGTextureHandle SceneDepth,
    const FScene& Scene,
    const FSceneView& View,
    uint64 FrameIndex,
    const FParticleSimFrameData* SimData)
{
    if (!TargetHDR.IsValid())
    {
        return;
    }

    const uint32 W = static_cast<uint32>(std::max(1, View.ViewportSize.X));
    const uint32 H = static_cast<uint32>(std::max(1, View.ViewportSize.Y));
    const uint32 Slot = static_cast<uint32>(FrameIndex % GMaxFramesInFlight);
    FRHIBufferRef ActiveUniformBuf = UniformBuffers[Slot];

    const uint32 RibbonSegCap = static_cast<uint32>(MaxBillboards);
    TArray<FBillboardData> CombinedBillboards = Scene.Billboards;
    for (const auto& R : Scene.Ribbons)
    {
        if (R.Points.size() < 2) continue;
        const float Fade = (R.LifetimeSec > 1e-4f) ? std::clamp(1.0f - R.AgeSec / R.LifetimeSec, 0.0f, 1.0f) : 1.0f;
        if (Fade <= 1e-3f) continue;
        for (size_t p = 0; p + 1 < R.Points.size() && CombinedBillboards.size() < RibbonSegCap; ++p)
        {
            const FVector Mid = (R.Points[p] + R.Points[p + 1]) * 0.5f;
            const float SegLen = (R.Points[p + 1] - R.Points[p]).Size();
            FBillboardData Seg;
            Seg.WorldPosition = Mid;
            Seg.Size = FVector2D(std::max(R.WidthCm, SegLen), R.WidthCm);
            Seg.Color = R.Color;
            Seg.Intensity = R.Intensity * Fade;
            Seg.Style = EBillboardStyle::SoftGlow;
            Seg.SoftFadeCm = 15.0f;
            CombinedBillboards.push_back(Seg);
        }
    }
    const uint32 BillboardCount = static_cast<uint32>(std::min<size_t>(CombinedBillboards.size(), MaxBillboards));

    // 1. Render simulated GPU particles if ParticleSimulation ran this frame
    const bool bDrawParticles = SimData && SimData->bValid && SimData->ActiveCount > 0u &&
                                SimData->ParticleBufH.IsValid() && BillboardPSO && ParticleBuffer;
    if (bDrawParticles)
    {
        const uint32 ActiveCount = SimData->ActiveCount;
        FRHIBufferRef ParticleUB = SimData->ActiveUniformBuf ? SimData->ActiveUniformBuf : ActiveUniformBuf;
        TArray<FRDGTextureUsage> Reads = { { SceneDepth, ERHIAccess::SRVGraphics } };
        TArray<FRDGTextureUsage> Writes = { { TargetHDR, ERHIAccess::RTV } };
        Builder.AddPass("Particle_RenderBillboards", Reads, Writes, { { SimData->ParticleBufH, ERHIAccess::SRVGraphics } }, {},
            [this, TargetHDR, SceneDepth, ParticleUB, ActiveCount, W, H](FRDGPassExecuteContext& Ctx)
        {
            if (!ParticleUB || !ParticleBuffer || !BillboardPSO) return;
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
            PC.Buffer0Idx    = ParticleBuffer->GetBindlessIndex();
            PC.UniformBufIdx = ParticleUB->GetBindlessIndex();
            PC.Arg2          = Ctx.GetTexture(SceneDepth)->GetBindlessIndex();
            PC.Arg3          = NearestSampler->GetBindlessIndex();
            Cmd.SetPushConstants(&PC, sizeof(PC));
            Cmd.Draw(6u, ActiveCount, 0u, 0u);
            Cmd.EndRendering();
        });
    }

    // 2. Standalone Scene Graph Billboard Nodes
    if (BillboardCount > 0u && StandaloneBillboardPSO)
    {
        TArray<FGPUBillboard> PackedBB(BillboardCount);
        for (uint32 i = 0; i < BillboardCount; ++i)
        {
            const auto& BB = CombinedBillboards[i];
            PackedBB[i].PosAndSizeX[0]   = BB.WorldPosition.X;
            PackedBB[i].PosAndSizeX[1]   = BB.WorldPosition.Y;
            PackedBB[i].PosAndSizeX[2]   = BB.WorldPosition.Z;
            PackedBB[i].PosAndSizeX[3]   = BB.Size.X;
            PackedBB[i].ColorAndInt[0]   = BB.Color.X;
            PackedBB[i].ColorAndInt[1]   = BB.Color.Y;
            PackedBB[i].ColorAndInt[2]   = BB.Color.Z;
            PackedBB[i].ColorAndInt[3]   = BB.Intensity;
            PackedBB[i].StyleAndSizeY[0] = static_cast<float>(static_cast<uint32>(BB.Style));
            PackedBB[i].StyleAndSizeY[1] = BB.Size.Y;
            PackedBB[i].StyleAndSizeY[2] = std::max(1.0f, BB.SoftFadeCm);
            PackedBB[i].StyleAndSizeY[3] = View.TimeSeconds;
            PackedBB[i].Pad[0] = 0.0f; PackedBB[i].Pad[1] = 0.0f;
            PackedBB[i].Pad[2] = 0.0f; PackedBB[i].Pad[3] = 0.0f;
        }

        const bool bUploadUniformHere = !bDrawParticles;
        FParticleUniformGPU U{};
        if (bUploadUniformHere)
        {
            std::memcpy(U.ViewProjMatrix, View.ViewProjMatrix.Data(), sizeof(U.ViewProjMatrix));
            std::memcpy(U.InvViewProjMatrix, View.InvViewProjMatrix.Data(), sizeof(U.InvViewProjMatrix));
            U.CameraPos[0] = View.CameraPosition.X;
            U.CameraPos[1] = View.CameraPosition.Y;
            U.CameraPos[2] = View.CameraPosition.Z;
            U.CameraPos[3] = View.TimeSeconds;
            U.CameraRight[0] = View.ViewMatrix.M[0][0];
            U.CameraRight[1] = View.ViewMatrix.M[1][0];
            U.CameraRight[2] = View.ViewMatrix.M[2][0];
            U.CameraRight[3] = 0.016f;
            U.CameraUp[0] = View.ViewMatrix.M[0][1];
            U.CameraUp[1] = View.ViewMatrix.M[1][1];
            U.CameraUp[2] = View.ViewMatrix.M[2][1];
            U.CameraUp[3] = 1.0f;
            U.Params[0] = 0u;
            U.Params[1] = MaxParticles;
            U.Params[2] = 0u;
            U.Params[3] = W;
            U.Params2[0] = static_cast<float>(H);
            U.Params2[1] = 1.0f;
            U.Params2[2] = View.NearZ;
            U.Params2[3] = 0.0f;
        }

        FRHIBufferRef ActiveBBBuf = BillboardBuffers[Slot];
        TArray<FRDGTextureUsage> Reads = { { SceneDepth, ERHIAccess::SRVGraphics } };
        TArray<FRDGTextureUsage> Writes = { { TargetHDR, ERHIAccess::RTV } };
        Builder.AddPass("Billboard_Render", Reads, Writes,
            [this, TargetHDR, SceneDepth, ActiveUniformBuf, ActiveBBBuf, PackedBB = std::move(PackedBB), U, BillboardCount, W, H, bUploadUniformHere](FRDGPassExecuteContext& Ctx)
        {
            if (!ActiveUniformBuf || !ActiveBBBuf || !StandaloneBillboardPSO) return;
            auto& Cmd = Ctx.RHICmdList;
            if (bUploadUniformHere)
            {
                Cmd.UpdateBuffer(ActiveUniformBuf, &U, sizeof(U));
            }
            Cmd.UpdateBuffer(ActiveBBBuf, PackedBB.data(), static_cast<uint64>(BillboardCount) * sizeof(FGPUBillboard));

            FRHIRenderingInfo Info;
            Info.RenderArea = { static_cast<int32>(W), static_cast<int32>(H) };
            Info.ColorAttachments = {
                { Ctx.GetTexture(TargetHDR), ELoadOp::Load, EStoreOp::Store, FLinearColor(0, 0, 0, 1) }
            };
            Cmd.BeginRendering(Info);
            Cmd.SetViewport(0.0f, 0.0f, static_cast<float>(W), static_cast<float>(H));
            Cmd.SetScissor(0, 0, W, H);
            Cmd.SetGraphicsPipeline(StandaloneBillboardPSO);

            FParticlePC PC{};
            PC.Buffer0Idx    = ActiveBBBuf->GetBindlessIndex();
            PC.UniformBufIdx = ActiveUniformBuf->GetBindlessIndex();
            PC.Arg2          = Ctx.GetTexture(SceneDepth)->GetBindlessIndex();
            PC.Arg3          = NearestSampler->GetBindlessIndex();
            Cmd.SetPushConstants(&PC, sizeof(PC));
            Cmd.Draw(6u, BillboardCount, 0u, 0u);
            Cmd.EndRendering();
        });
    }
}

void FParticleAndBillboardPass::AddToRDG(
    FRDGBuilder& Builder,
    FRDGTextureHandle TargetHDR,
    FRDGTextureHandle SceneDepth,
    const FScene& Scene,
    const FSceneView& View,
    uint64 FrameIndex)
{
    const FParticleSimFrameData SimData = AddSimulationToRDG(Builder, Scene, View, FrameIndex, ERHIQueueType::Graphics);
    AddRenderToRDG(Builder, TargetHDR, SceneDepth, Scene, View, FrameIndex, SimData.bValid ? &SimData : nullptr);
}
