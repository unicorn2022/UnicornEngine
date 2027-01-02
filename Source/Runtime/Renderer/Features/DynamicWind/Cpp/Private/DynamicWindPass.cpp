#include "DynamicWindPass.h"
#include "DynamicRHI.h"
#include "ShaderCompiler.h"
#include "UE59ExtendedGpuTypes.h"

namespace
{
    struct FDynamicWindPC
    {
        uint32 WindFieldBufIdx;
        uint32 PrevSpringBufIdx;
        uint32 CurrSpringBufIdx;
        uint32 SpringCount;
        float  TimeSec;
        uint32 Pad0;
        uint32 Pad1;
        uint32 Pad2;
    };
    static_assert(sizeof(FDynamicWindPC) == 32, "FDynamicWindPC must be 32 bytes");
}

FDynamicWindPass::FDynamicWindPass()
{
    Desc.TypeName = "DynamicWindPass";
    Desc.StageId = "DynamicWind";
    Desc.DisplayName = LOCTEXT("Pass_DynWind", "物理风场阶段: 异步解析阻尼谐振子风场解算");
    Desc.Category = LOCTEXT("Cat_Sim", "物理仿真");
    Desc.BriefDescription = LOCTEXT("Pass_DynWind_Brief",
        "与骨骼蒙皮解耦的 Tier-1 AsyncCompute 独立风场仿真阶段，采用无条件稳定的闭式阻尼谐振子积分驱动植被与柔性枝干。");
    Desc.Outputs = {
        { "WindSpringBuffer", LOCTEXT("Pin_WindBuf", "风场弹簧位移缓冲"), LOCTEXT("Pin_WindBuf_D", "FWindSpringStateGPU SSBO"), EPassPinDirection::Output, EPassResourceKind::Buffer }
    };
}

FPassMemoryFootprint FDynamicWindPass::GetMemoryFootprint(const FIntPoint& /*ViewportSize*/) const
{
    FPassMemoryFootprint FP{};
    FP.GpuPersistentBytes = 2ull * DefaultSpringCapacity * sizeof(FWindSpringStateGPU) +
                            GMaxFramesInFlight * sizeof(FDynamicWindFieldGPU);
    return FP;
}

void FDynamicWindPass::ResetHistoryResources()
{
    bInitializedSprings = false;
}

bool FDynamicWindPass::Initialize(FDynamicRHI& RHI)
{
    auto& SCM = FShaderCompilerManager::Get();
    SCM.InitializeDefaultMappings();
    const auto Out = SCM.CompileShader({ "/Features/DynamicWind/DynamicWindIntegrate.usf", "IntegrateDynamicWindCS", EShaderFrequency::Compute });
    if (!Out.bSuccess)
    {
        return false;
    }

    IntegrateWindPSO = RHI.CreateComputePipelineState(
        RHI.CreateShader(EShaderFrequency::Compute, Out.SpirvBytes, "IntegrateDynamicWindCS", "DynamicWind_IntegrateCS"),
        "DynamicWind_IntegratePSO");

    TArray<FWindSpringStateGPU> InitSprings(DefaultSpringCapacity);
    for (uint32 i = 0; i < DefaultSpringCapacity; ++i)
    {
        InitSprings[i].DisplacementAndPhase = { 0.0f, 0.0f, 0.0f, static_cast<float>(i) * 0.37f };
        InitSprings[i].VelocityAndStiffness = { 0.0f, 0.0f, 0.0f, 0.8f + 0.4f * static_cast<float>(i & 7u) / 7.0f };
    }

    for (uint32 i = 0; i < 2u; ++i)
    {
        SpringStateBuffers[i] = RHI.CreateBuffer(
            { DefaultSpringCapacity * sizeof(FWindSpringStateGPU), sizeof(FWindSpringStateGPU),
              EBufferUsageFlags::StorageBuffer | EBufferUsageFlags::TransferDst,
              FString("DynamicWind_Springs_") + std::to_string(i) },
            InitSprings.data());
    }

    for (uint32 i = 0; i < GMaxFramesInFlight; ++i)
    {
        WindFieldBuffers[i] = RHI.CreateBuffer({
            sizeof(FDynamicWindFieldGPU), sizeof(FDynamicWindFieldGPU),
            EBufferUsageFlags::StorageBuffer | EBufferUsageFlags::CpuVisible,
            FString("DynamicWind_Field_") + std::to_string(i)
        });
    }

    bInitializedSprings = true;
    return IntegrateWindPSO && SpringStateBuffers[0] && WindFieldBuffers[0];
}

void FDynamicWindPass::Shutdown()
{
    for (uint32 i = 0; i < GMaxFramesInFlight; ++i)
    {
        WindFieldBuffers[i].reset();
    }
    SpringStateBuffers[0].reset();
    SpringStateBuffers[1].reset();
    IntegrateWindPSO.reset();
    bInitializedSprings = false;
}

FRDGBufferHandle FDynamicWindPass::AddToRDG(
    FRDGBuilder& Builder,
    const FScene& /*Scene*/,
    float TimeSec,
    float DeltaTimeSec,
    uint64 FrameIndex,
    ERHIQueueType QueueType)
{
    if (!IntegrateWindPSO || !SpringStateBuffers[0])
    {
        return {};
    }

    const uint32 Slot    = static_cast<uint32>(FrameIndex % GMaxFramesInFlight);
    const uint32 CurrIdx = static_cast<uint32>(FrameIndex & 1ull);
    const uint32 PrevIdx = CurrIdx ^ 1u;

    FRHIBufferRef FieldBuf = WindFieldBuffers[Slot];
    FRDGBufferHandle FieldH = Builder.RegisterExternalBuffer("DynamicWind_Field", FieldBuf, ERHIAccess::CopyDst);
    FRDGBufferHandle PrevH  = Builder.RegisterExternalBuffer("DynamicWind_PrevSprings", SpringStateBuffers[PrevIdx], ERHIAccess::SRVCompute);
    FRDGBufferHandle CurrH  = Builder.RegisterExternalBuffer("DynamicWind_CurrSprings", SpringStateBuffers[CurrIdx], ERHIAccess::UAVCompute);
    Builder.QueueBufferExtraction(CurrH, ERHIAccess::SRVCompute);

    const FVector Dir = WindDirection.GetSafeNormal();
    FDynamicWindFieldGPU Field{};
    Field.WindDirAndSpeed    = { Dir.X, Dir.Y, Dir.Z, WindSpeed };
    Field.GustFreqAndDamping = { GustFrequency, DampingRatio, NaturalOmega, std::clamp(DeltaTimeSec, 0.0f, 0.1f) };

    FRDGBuilder::FRDGStageScope StageScope(Builder, "DynamicWind", QueueType);
    Builder.AddPass(
        "DynamicWind_IntegrateSprings",
        {}, {},
        { { PrevH, ERHIAccess::SRVCompute } },
        { { FieldH, ERHIAccess::CopyDst }, { CurrH, ERHIAccess::UAVCompute } },
        [this, Field, FieldBuf, PrevIdx, CurrIdx, TimeSec](FRDGPassExecuteContext& Ctx)
    {
        auto& Cmd = Ctx.RHICmdList;
        Cmd.UpdateBuffer(FieldBuf, &Field, sizeof(Field));

        FDynamicWindPC PC{};
        PC.WindFieldBufIdx  = FieldBuf->GetBindlessIndex();
        PC.PrevSpringBufIdx = SpringStateBuffers[PrevIdx]->GetBindlessIndex();
        PC.CurrSpringBufIdx = SpringStateBuffers[CurrIdx]->GetBindlessIndex();
        PC.SpringCount      = DefaultSpringCapacity;
        PC.TimeSec          = TimeSec;

        Cmd.SetComputePipeline(IntegrateWindPSO);
        Cmd.SetPushConstants(&PC, sizeof(PC));
        Cmd.Dispatch((DefaultSpringCapacity + 63u) / 64u, 1u, 1u);
    });

    return CurrH;
}
