#include "DeferredDecalPass.h"
#include "DynamicRHI.h"
#include "ShaderCompiler.h"
#include <cstring>

namespace
{
    struct FGPUDecal
    {
        float InvDecalMatrix[16];  // 0..63
        float DecalUpAndStyle[4];  // 64..79: xyz = up, w = style
        float ColorAndOpacity[4];  // 80..95: rgb = color, w = opacity
        float RoughMetalPad[4];    // 96..111: x = roughness, y = metallic
        uint32 TexAndBlend[4];     // 112..127: x=AlbedoIdx, y=NormalIdx, z=ORMIdx, w=BlendMode
    };
    static_assert(sizeof(FGPUDecal) == 128, "FGPUDecal must be 128 bytes");

    struct FDecalViewUniformLocal
    {
        float InvViewProjMatrix[16]; // 0..63
        uint32 Params[4];            // 64..79: x=W, y=H, z=DecalCount, w=LinearClampSamplerIdx
    };
    static_assert(sizeof(FDecalViewUniformLocal) == 80, "FDecalViewUniformLocal must be 80 bytes");

    struct FDecalPC
    {
        uint32 DepthIdx;
        uint32 GBufferAUavIdx;
        uint32 GBufferBUavIdx;
        uint32 GBufferCUavIdx;
        uint32 ViewBufIdx;
        uint32 DecalBufIdx;
        uint32 NearestSamplerIdx;
        uint32 ViewportWidth;
        uint32 ViewportHeight;
        uint32 Pad0;
        uint32 Pad1;
        uint32 Pad2;
    };
}

FDeferredDecalPass::FDeferredDecalPass()
{
    Desc.TypeName = "DeferredDecalPass";
    Desc.StageId = "DeferredDecal";
    Desc.DisplayName = LOCTEXT("Pass_DeferredDecal", "延迟贴花: OBB 屏幕空间投影");
    Desc.Category = LOCTEXT("Cat_Decal", "延迟贴花");
    Desc.BriefDescription = LOCTEXT("Pass_DeferredDecal_Brief",
        "基于 SceneDepth 重建世界坐标，将场景树上最多 64 个 Decal 节点的 OBB 投影至 GBuffer_AlbedoMetallic/GBuffer_NormalRoughness，支持纹章圆环、焦痕、科技网格与潮湿水渍四种材质覆盖。");
    Desc.Inputs = {
        { "SceneDepth", LOCTEXT("Pin_Depth", "场景深度"), LOCTEXT("Pin_Depth_D", "Reversed-Z 深度"), EPassPinDirection::Input, EPassResourceKind::Texture2D, EPixelFormat::D32_SFLOAT }
    };
    Desc.Outputs = {
        { "GBuffer_AlbedoMetallic",  LOCTEXT("Pin_GBuffer_AlbedoMetallic", "基础色/金属度 (AlbedoMetallic)"), LOCTEXT("Pin_GBA_D", "原地混合贴花颜色/金属度"), EPassPinDirection::Output, EPassResourceKind::Texture2D, EPixelFormat::R8G8B8A8_UNORM },
        { "GBuffer_NormalRoughness", LOCTEXT("Pin_GBuffer_NormalRoughness", "法线/粗糙度/清漆 (NormalRoughness)"), LOCTEXT("Pin_GBB_D", "原地混合贴花粗糙度"),     EPassPinDirection::Output, EPassResourceKind::Texture2D, EPixelFormat::R16G16B16A16_UNORM }
    };
    Desc.PrivateResources = {
        { "DecalBuffer[2]", LOCTEXT("Res_DecalBuf", "双缓冲贴花列表"), EPassResourceKind::Buffer, "64 × 128B ×2", 0, MaxDecals * sizeof(FGPUDecal) * GMaxFramesInFlight, true }
    };
}

FPassMemoryFootprint FDeferredDecalPass::GetMemoryFootprint(const FIntPoint& /*ViewportSize*/) const
{
    FPassMemoryFootprint FP;
    FP.CpuPersistentBytes = sizeof(FDecalViewUniformLocal) * GMaxFramesInFlight;
    FP.GpuPersistentBytes = (sizeof(FDecalViewUniformLocal) + MaxDecals * sizeof(FGPUDecal)) * GMaxFramesInFlight;
    FP.GpuTransientEstBytes = 0;
    return FP;
}

bool FDeferredDecalPass::Initialize(FDynamicRHI& RHI)
{
    NearestSampler = RHI.CreateSampler({ ESamplerFilter::Nearest, ESamplerAddressMode::ClampToEdge, 1.0f });
    LinearClampSampler = RHI.CreateSampler({ ESamplerFilter::Linear, ESamplerAddressMode::ClampToEdge, 4.0f });

    auto& SCM = FShaderCompilerManager::Get();
    const auto Out = SCM.CompileShader({ "/Features/DeferredDecal/DeferredDecal.usf", "MainCS", EShaderFrequency::Compute });
    if (!Out.bSuccess)
    {
        return false;
    }

    DecalPSO = RHI.CreateComputePipelineState(
        RHI.CreateShader(EShaderFrequency::Compute, Out.SpirvBytes, "MainCS", "DeferredDecal_CS"), "DeferredDecal_PSO");

    for (uint32 i = 0; i < GMaxFramesInFlight; ++i)
    {
        ViewBuffers[i] = RHI.CreateBuffer({
            sizeof(FDecalViewUniformLocal), 16,
            EBufferUsageFlags::StorageBuffer | EBufferUsageFlags::CpuVisible,
            FString("Decal_View_") + std::to_string(i)
        });
        DecalBuffers[i] = RHI.CreateBuffer({
            MaxDecals * sizeof(FGPUDecal), sizeof(FGPUDecal),
            EBufferUsageFlags::StorageBuffer | EBufferUsageFlags::CpuVisible,
            FString("Decal_List_") + std::to_string(i)
        });
    }

    return NearestSampler && LinearClampSampler && DecalPSO && ViewBuffers[0] && DecalBuffers[0];
}

void FDeferredDecalPass::Shutdown()
{
    for (uint32 i = 0; i < GMaxFramesInFlight; ++i)
    {
        DecalBuffers[i].reset();
        ViewBuffers[i].reset();
    }
    DecalPSO.reset();
    LinearClampSampler.reset();
    NearestSampler.reset();
}

void FDeferredDecalPass::AddToRDG(
    FRDGBuilder& Builder,
    const FGBufferTargets& GBuffer,
    const FScene& Scene,
    const FSceneView& View,
    uint64 FrameIndex)
{
    if (!DecalPSO || Scene.Decals.empty())
    {
        return;
    }

    const uint32 W = static_cast<uint32>(std::max(1, View.ViewportSize.X));
    const uint32 H = static_cast<uint32>(std::max(1, View.ViewportSize.Y));
    const uint32 DecalCount = static_cast<uint32>(std::min<size_t>(Scene.Decals.size(), MaxDecals));
    const uint32 Slot = static_cast<uint32>(FrameIndex % GMaxFramesInFlight);

    TArray<FDecalData> SortedDecals = Scene.Decals;
    std::stable_sort(SortedDecals.begin(), SortedDecals.end(),
        [](const FDecalData& A, const FDecalData& B) { return A.SortOrder < B.SortOrder; });

    FDecalViewUniformLocal U{};
    std::memcpy(U.InvViewProjMatrix, View.InvViewProjMatrix.Data(), sizeof(U.InvViewProjMatrix));
    U.Params[0] = W;
    U.Params[1] = H;
    U.Params[2] = DecalCount;
    U.Params[3] = LinearClampSampler ? LinearClampSampler->GetBindlessIndex() : NearestSampler->GetBindlessIndex();

    TArray<FGPUDecal> Packed(DecalCount);
    for (uint32 i = 0; i < DecalCount; ++i)
    {
        const auto& Src = SortedDecals[i];
        std::memcpy(Packed[i].InvDecalMatrix, Src.InvDecalMatrix.Data(), sizeof(Packed[i].InvDecalMatrix));
        Packed[i].DecalUpAndStyle[0] = Src.DecalUp.X;
        Packed[i].DecalUpAndStyle[1] = Src.DecalUp.Y;
        Packed[i].DecalUpAndStyle[2] = Src.DecalUp.Z;
        Packed[i].DecalUpAndStyle[3] = static_cast<float>(static_cast<uint32>(Src.Style));
        Packed[i].ColorAndOpacity[0] = Src.Color.X;
        Packed[i].ColorAndOpacity[1] = Src.Color.Y;
        Packed[i].ColorAndOpacity[2] = Src.Color.Z;
        float DecayFade = 1.0f;
        if (Src.LifetimeSec > 1e-4f)
        {
            DecayFade = std::clamp(1.0f - Src.AgeSec / Src.LifetimeSec, 0.0f, 1.0f);
        }
        Packed[i].ColorAndOpacity[3] = Src.Opacity * DecayFade;
        Packed[i].RoughMetalPad[0]   = Src.Roughness;
        Packed[i].RoughMetalPad[1]   = Src.Metallic;
        Packed[i].RoughMetalPad[2]   = 0.0f;
        Packed[i].RoughMetalPad[3]   = 0.0f;
        Packed[i].TexAndBlend[0]     = Src.AlbedoTexture ? Src.AlbedoTexture->GetBindlessIndex() : 0xFFFFu;
        Packed[i].TexAndBlend[1]     = Src.NormalTexture ? Src.NormalTexture->GetBindlessIndex() : 0xFFFFu;
        Packed[i].TexAndBlend[2]     = Src.ORMTexture    ? Src.ORMTexture->GetBindlessIndex()    : 0xFFFFu;
        Packed[i].TexAndBlend[3]     = static_cast<uint32>(Src.BlendMode);
    }

    FRHIBufferRef ActiveViewBuf = ViewBuffers[Slot];
    FRHIBufferRef ActiveDecalBuf = DecalBuffers[Slot];

    TArray<FRDGTextureUsage> Reads = {
        { GBuffer.SceneDepth, ERHIAccess::SRVCompute }
    };
    TArray<FRDGTextureUsage> Writes = {
        { GBuffer.GBufferA, ERHIAccess::UAVCompute },
        { GBuffer.GBufferB, ERHIAccess::UAVCompute },
        { GBuffer.GBufferC, ERHIAccess::UAVCompute }
    };

    Builder.AddPass("DeferredDecalPass", Reads, Writes,
        [this, GBuffer, ActiveViewBuf, ActiveDecalBuf, U, Packed, DecalCount, W, H](FRDGPassExecuteContext& Ctx)
    {
        if (!ActiveViewBuf || !ActiveDecalBuf) return;
        auto& Cmd = Ctx.RHICmdList;
        Cmd.UpdateBuffer(ActiveViewBuf, &U, sizeof(U));
        Cmd.UpdateBuffer(ActiveDecalBuf, Packed.data(), static_cast<uint64>(DecalCount) * sizeof(FGPUDecal));
        Cmd.SetComputePipeline(DecalPSO);

        FDecalPC PC{};
        PC.DepthIdx          = Ctx.GetTexture(GBuffer.SceneDepth)->GetBindlessIndex();
        PC.GBufferAUavIdx    = Ctx.GetTexture(GBuffer.GBufferA)->GetBindlessUAVIndex();
        PC.GBufferBUavIdx    = Ctx.GetTexture(GBuffer.GBufferB)->GetBindlessUAVIndex();
        PC.GBufferCUavIdx    = Ctx.GetTexture(GBuffer.GBufferC)->GetBindlessUAVIndex();
        PC.ViewBufIdx        = ActiveViewBuf->GetBindlessIndex();
        PC.DecalBufIdx       = ActiveDecalBuf->GetBindlessIndex();
        PC.NearestSamplerIdx = NearestSampler->GetBindlessIndex();
        PC.ViewportWidth     = W;
        PC.ViewportHeight    = H;

        Cmd.SetPushConstants(&PC, sizeof(PC));
        Cmd.Dispatch((W + 7u) / 8u, (H + 7u) / 8u, 1u);
    });
}
