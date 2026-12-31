#include "PathTracingPass.h"
#include "DynamicRHI.h"
#include "ShaderCompiler.h"
#include "SharedGpuTypes.h"
#include <cstring>

namespace
{
    struct FPathTracingPC
    {
        uint32 UniformBufIdx;
        uint32 OutHDRUavIdx;
        uint32 OutDepthUavIdx;
        uint32 OutAlbedoRoughUavIdx;
        uint32 OutNormalDepthUavIdx;
        uint32 OutEmissiveUavIdx;
        uint32 OutMotionVecUavIdx;
        uint32 Pad0;
    };

    struct FDepthBlitPC
    {
        uint32 DepthTexIdx;
        uint32 Width;
        uint32 Height;
        uint32 Pad;
    };

    constexpr uint32 MaxPTDecals = 64u;

    struct FAccumPC
    {
        uint32 CurrHDRIdx;
        uint32 AccumUavIdx;
        uint32 OutHDRUavIdx;
        uint32 Width;
        uint32 Height;
        uint32 FrameCount;
        uint32 MaxFrames;
        uint32 Pad0;
    };
}

FUnbiasedPathTracerPass::FUnbiasedPathTracerPass()
{
    Desc.TypeName = "UnbiasedPathTracerPass";
    Desc.StageId = "RayTracingCore";
    Desc.DisplayName = LOCTEXT("Pass_UnbiasedPT", "光追核心: 单向蒙特卡洛路径追踪 (PT + RIS-NEE + MIS)");
    Desc.Category = LOCTEXT("Cat_PathTracing", "纯光追管线");
    Desc.BriefDescription = LOCTEXT("Pass_UnbiasedPT_Brief",
        "Unidirectional Monte Carlo Path Tracing（单向蒙特卡洛路径追踪，硬件 VK_KHR_ray_query）：主射线、动态 TLAS、Alpha-Masked 裁切、多弹射 GGX+Lambertian 重要性采样、RIS 多灯蓄水池重采样显式 NEE + Balance Heuristic MIS（太阳/点光/自发光三角形 CDF）与无偏 Russian Roulette。");
    Desc.Outputs = {
        { "PathTracingHDR", LOCTEXT("Pin_PTHDR", "路径追踪 HDR"), LOCTEXT("Pin_PTHDR_D", "单帧线性 HDR 辐射度输出"), EPassPinDirection::Output, EPassResourceKind::Texture2D, EPixelFormat::R16G16B16A16_SFLOAT }
    };
    Desc.PrivateResources = {
        { "PTUniform[2]", LOCTEXT("Res_PTUBO", "双缓冲路径追踪常量"), EPassResourceKind::Buffer, "304B ×2", 0, sizeof(FPathTracingUniformGPU) * GMaxFramesInFlight, true }
    };
}

FPassMemoryFootprint FUnbiasedPathTracerPass::GetMemoryFootprint(const FIntPoint& ViewportSize) const
{
    const uint64 Pixels = static_cast<uint64>(std::max(1, ViewportSize.X)) * static_cast<uint64>(std::max(1, ViewportSize.Y));
    FPassMemoryFootprint FP;
    FP.GpuPersistentBytes = sizeof(FPathTracingUniformGPU) * GMaxFramesInFlight + MaxPTPointLights * sizeof(FDDGIPointLightGPU) * GMaxFramesInFlight;
    FP.GpuTransientEstBytes = Pixels * 8ull;
    return FP;
}

bool FUnbiasedPathTracerPass::Initialize(FDynamicRHI& RHI)
{
    bHardwareRayQueryAvailable = RHI.GetCapabilities().bRayQuery;
    LinearRepeatSampler = RHI.CreateSampler({ ESamplerFilter::Linear, ESamplerAddressMode::Repeat, 4.0f });
    LinearClampSampler  = RHI.CreateSampler({ ESamplerFilter::Linear, ESamplerAddressMode::ClampToEdge, 1.0f });

    auto& SCM = FShaderCompilerManager::Get();
    FShaderCompileRequest Req{ "/Features/PathTracing/PathTracing.usf", "MainCS", EShaderFrequency::Compute };
    if (bHardwareRayQueryAvailable)
    {
        Req.Defines.push_back({ "UNICORN_ENABLE_RAY_QUERY", "1" });
    }
    const auto Out = SCM.CompileShader(Req);
    if (!Out.bSuccess)
    {
        return false;
    }

    PathTracingPSO = RHI.CreateComputePipelineState(
        RHI.CreateShader(EShaderFrequency::Compute, Out.SpirvBytes, "MainCS", "PathTracing_CS"), "PathTracing_PSO");

    const auto BlitVSOut = SCM.CompileShader({ "/Features/PathTracing/PathTracingDepthBlit.usf", "MainVS", EShaderFrequency::Vertex });
    const auto BlitPSOut = SCM.CompileShader({ "/Features/PathTracing/PathTracingDepthBlit.usf", "MainPS", EShaderFrequency::Pixel });
    if (BlitVSOut.bSuccess && BlitPSOut.bSuccess)
    {
        FRHIGraphicsPipelineDesc BDesc;
        BDesc.VertexShader = RHI.CreateShader(EShaderFrequency::Vertex, BlitVSOut.SpirvBytes, "MainVS", "PTDepthBlit_VS");
        BDesc.PixelShader  = RHI.CreateShader(EShaderFrequency::Pixel,  BlitPSOut.SpirvBytes, "MainPS", "PTDepthBlit_PS");
        BDesc.ColorAttachmentFormats = {};
        BDesc.DepthAttachmentFormat = EPixelFormat::D32_SFLOAT;
        BDesc.CullMode = ECullMode::None;
        BDesc.bDepthTestEnable = true;
        BDesc.bDepthWriteEnable = true;
        BDesc.DepthCompareOp = ECompareOp::Always;
        BDesc.DebugName = "PTDepthBlit_PSO";
        DepthBlitPSO = RHI.CreateGraphicsPipelineState(BDesc);
    }

    for (uint32 i = 0; i < GMaxFramesInFlight; ++i)
    {
        UniformBuffers[i] = RHI.CreateBuffer({
            sizeof(FPathTracingUniformGPU), sizeof(FPathTracingUniformGPU),
            EBufferUsageFlags::StorageBuffer | EBufferUsageFlags::CpuVisible,
            FString("PathTracing_Uniform_") + std::to_string(i)
        });
        PointLightBuffers[i] = RHI.CreateBuffer({
            MaxPTPointLights * sizeof(FDDGIPointLightGPU), sizeof(FDDGIPointLightGPU),
            EBufferUsageFlags::StorageBuffer | EBufferUsageFlags::CpuVisible,
            FString("PathTracing_PointLights_") + std::to_string(i)
        });
        DecalBuffers[i] = RHI.CreateBuffer({
            MaxPTDecals * sizeof(FDecalEntryGPU), sizeof(FDecalEntryGPU),
            EBufferUsageFlags::StorageBuffer | EBufferUsageFlags::CpuVisible,
            FString("PathTracing_Decals_") + std::to_string(i)
        });
    }

    return LinearRepeatSampler && LinearClampSampler && PathTracingPSO && DepthBlitPSO &&
           UniformBuffers[0] && PointLightBuffers[0] && DecalBuffers[0];
}

void FUnbiasedPathTracerPass::Shutdown()
{
    for (uint32 i = 0; i < GMaxFramesInFlight; ++i)
    {
        DecalBuffers[i].reset();
        PointLightBuffers[i].reset();
        UniformBuffers[i].reset();
    }
    DepthBlitPSO.reset();
    PathTracingPSO.reset();
    LinearClampSampler.reset();
    LinearRepeatSampler.reset();
}

FRDGTextureHandle FUnbiasedPathTracerPass::AddToRDG(
    FRDGBuilder& Builder,
    const FScene& Scene,
    const FGPUScene& GPUScene,
    const FSceneView& View,
    uint64 FrameIndex,
    bool bDirectOnly,
    FRDGTextureHandle* OutSceneDepth,
    bool bEnableDecals,
    FPathTracingGuides* OutGuides)
{
    const uint32 W = static_cast<uint32>(std::max(1, View.ViewportSize.X));
    const uint32 H = static_cast<uint32>(std::max(1, View.ViewportSize.Y));

    FRDGTextureHandle OutHDR = Builder.CreateTexture("PathTracingHDR",
        { W, H, 1, 1, EPixelFormat::R16G16B16A16_SFLOAT,
          ETextureUsageFlags::Storage | ETextureUsageFlags::Sampled | ETextureUsageFlags::RenderTarget });
    FRDGTextureHandle LinearDepthTex = Builder.CreateTexture("PathTracingDepthR32F",
        { W, H, 1, 1, EPixelFormat::R32_SFLOAT,
          ETextureUsageFlags::Storage | ETextureUsageFlags::Sampled });
    FRDGTextureHandle SceneDepthD32 = Builder.CreateTexture("SceneDepth",
        { W, H, 1, 1, EPixelFormat::D32_SFLOAT,
          ETextureUsageFlags::DepthStencil | ETextureUsageFlags::Sampled });
    FRDGTextureHandle GuideAlbedo = Builder.CreateTexture("PTGuideAlbedo",
        { W, H, 1, 1, EPixelFormat::R16G16B16A16_SFLOAT,
          ETextureUsageFlags::Storage | ETextureUsageFlags::Sampled });
    FRDGTextureHandle GuideNormalDepth = Builder.CreateTexture("PTGuideNormalDepth",
        { W, H, 1, 1, EPixelFormat::R32G32B32A32_SFLOAT,
          ETextureUsageFlags::Storage | ETextureUsageFlags::Sampled });
    FRDGTextureHandle GuideEmissive = Builder.CreateTexture("PTGuideEmissive",
        { W, H, 1, 1, EPixelFormat::R16G16B16A16_SFLOAT,
          ETextureUsageFlags::Storage | ETextureUsageFlags::Sampled });
    FRDGTextureHandle GuideMotionVec = Builder.CreateTexture("PTMotionVector",
        { W, H, 1, 1, EPixelFormat::R16G16_SFLOAT,
          ETextureUsageFlags::Storage | ETextureUsageFlags::Sampled });
    if (OutSceneDepth)
    {
        *OutSceneDepth = SceneDepthD32;
    }
    if (OutGuides)
    {
        OutGuides->AlbedoRoughness = GuideAlbedo;
        OutGuides->NormalDepth     = GuideNormalDepth;
        OutGuides->Emissive        = GuideEmissive;
        OutGuides->MotionVector    = GuideMotionVec;
    }

    if (!PathTracingPSO || !bHardwareRayQueryAvailable || !GPUScene.HasAccelerationStructure())
    {
        return OutHDR;
    }

    const uint32 Slot = static_cast<uint32>(FrameIndex % GMaxFramesInFlight);
    FRHIBufferRef ActiveUB = UniformBuffers[Slot];
    FRHIBufferRef ActiveLB = PointLightBuffers[Slot];
    FRHIBufferRef ActiveDB = DecalBuffers[Slot];

    const uint32 LightCount = static_cast<uint32>(std::min<size_t>(Scene.PointLights.size(), MaxPTPointLights));
    TArray<FDDGIPointLightGPU> PackedLights(LightCount);
    for (uint32 i = 0; i < LightCount; ++i)
    {
        const auto& Src = Scene.PointLights[i];
        PackedLights[i].Position = { Src.Position.X, Src.Position.Y, Src.Position.Z };
        PackedLights[i].Radius = Src.Radius;
        PackedLights[i].Color = { Src.Color.X, Src.Color.Y, Src.Color.Z };
        PackedLights[i].Intensity = Src.Intensity;
    }

    TArray<FDecalEntryGPU> PackedDecals;
    if (bEnableDecals && !Scene.Decals.empty())
    {
        TArray<FDecalData> SortedDecals = Scene.Decals;
        std::stable_sort(SortedDecals.begin(), SortedDecals.end(),
            [](const FDecalData& A, const FDecalData& B) { return A.SortOrder < B.SortOrder; });
        const uint32 DecalCount = static_cast<uint32>(std::min<size_t>(SortedDecals.size(), MaxPTDecals));
        PackedDecals.resize(DecalCount);
        for (uint32 i = 0; i < DecalCount; ++i)
        {
            const auto& Src = SortedDecals[i];
            PackedDecals[i].InvWorld.StoreFrom(Src.InvDecalMatrix);
            PackedDecals[i].UpStyle = { Src.DecalUp.X, Src.DecalUp.Y, Src.DecalUp.Z, static_cast<float>(static_cast<uint32>(Src.Style)) };
            PackedDecals[i].ColOpacity = { Src.Color.X, Src.Color.Y, Src.Color.Z, Src.Opacity };
            PackedDecals[i].RoughMetal = { Src.Roughness, Src.Metallic, 0.0f, 0.0f };
            PackedDecals[i].TexBlend[0] = Src.AlbedoTexture ? Src.AlbedoTexture->GetBindlessIndex() : 0xFFFFu;
            PackedDecals[i].TexBlend[1] = Src.NormalTexture ? Src.NormalTexture->GetBindlessIndex() : 0xFFFFu;
            PackedDecals[i].TexBlend[2] = Src.ORMTexture    ? Src.ORMTexture->GetBindlessIndex()    : 0xFFFFu;
            PackedDecals[i].TexBlend[3] = static_cast<uint32>(Src.BlendMode);
        }
    }

    FPathTracingUniformGPU U{};
    U.InvViewProj.StoreFrom(View.InvViewProjMatrixUnjittered);
    U.ViewProjUnjit.StoreFrom(View.ViewProjMatrixUnjittered);
    U.PrevViewProjUnjit.StoreFrom(View.PrevViewProjMatrixUnjittered);
    U.CameraPos = { View.CameraPosition.X, View.CameraPosition.Y, View.CameraPosition.Z };
    U.NearZ = View.NearZ;
    const FVector LDir = (-Scene.DirectionalLight.Direction).GetSafeNormal();
    U.DirLightDir = { LDir.X, LDir.Y, LDir.Z };
    U.DirLightIntensity = Scene.DirectionalLight.bEnabled ? Scene.DirectionalLight.Intensity : 0.0f;
    U.DirLightColor = { Scene.DirectionalLight.Color.X, Scene.DirectionalLight.Color.Y, Scene.DirectionalLight.Color.Z };
    U.PointLightBufIdx = ActiveLB ? ActiveLB->GetBindlessIndex() : UINT32_MAX;
    U.PointLightCount = LightCount;
    U.ViewportW = W;
    U.ViewportH = H;
    U.FrameIndex = static_cast<uint32>(FrameIndex);
    U.SamplesPerPixel = std::clamp(SamplesPerPixel, 1u, 16u);
    U.MaxBounces = bDirectOnly ? 1u : std::clamp(MaxBounces, 1u, 16u);
    U.RRStartBounce = std::clamp(RRStartBounce, 1u, 8u);
    const uint32 RisM = std::clamp(EmissiveRISCandidates, 1u, 64u);
    const uint32 PsrThreshU8 = static_cast<uint32>(std::clamp(PSRRoughnessThreshold, 0.0f, 1.0f) * 255.0f + 0.5f) & 0xFFu;
    U.ModeFlags = (bDirectOnly ? 1u : 0u) | (bEnableEmissiveNEE ? 2u : 0u) | (bEnableSky ? 4u : 0u) |
                  (bEnablePSR ? 8u : 0u) | (PsrThreshU8 << 8u) | (RisM << 16u);
    U.TLASSlot = GPUScene.GetActiveTLASSlot();
    U.LinearRepeatSamplerIdx = LinearRepeatSampler->GetBindlessIndex();
    U.LinearClampSamplerIdx  = LinearClampSampler->GetBindlessIndex();
    U.GPUSceneInstanceBufIdx   = GPUScene.InstanceBuffer ? GPUScene.InstanceBuffer->GetBindlessIndex() : UINT32_MAX;
    U.GPUSceneVertexBufIdx     = GPUScene.VertexPoolBuffer ? GPUScene.VertexPoolBuffer->GetBindlessIndex() : UINT32_MAX;
    U.GPUSceneRTIndexBufIdx    = GPUScene.RTIndexBuffer ? GPUScene.RTIndexBuffer->GetBindlessIndex() : UINT32_MAX;
    U.GPUSceneRTTriMatBufIdx   = GPUScene.RTTriangleMaterialBuffer ? GPUScene.RTTriangleMaterialBuffer->GetBindlessIndex() : UINT32_MAX;
    U.GPUSceneMaterialBufIdx   = GPUScene.MaterialBuffer ? GPUScene.MaterialBuffer->GetBindlessIndex() : UINT32_MAX;
    U.GPUSceneRTInstInfoBufIdx = GPUScene.RTInstanceInfoBuffer ? GPUScene.RTInstanceInfoBuffer->GetBindlessIndex() : UINT32_MAX;
    U.EmissiveTriBufIdx        = GPUScene.HasEmissiveTriangles() ? GPUScene.EmissiveTriangleBuffer->GetBindlessIndex() : UINT32_MAX;
    U.EmissiveTriCount         = GPUScene.HasEmissiveTriangles() ? GPUScene.GetEmissiveTriangleCount() : 0u;
    U.EmissiveTriLookupBufIdx  = (GPUScene.HasEmissiveTriangles() && GPUScene.RTTriangleEmissiveIndexBuffer) ? GPUScene.RTTriangleEmissiveIndexBuffer->GetBindlessIndex() : UINT32_MAX;
    FRHIBufferRef SkinRTBuf    = GPUScene.GetActiveSkinnedRTBuffer();
    U.SkinnedRTInstBufIdx      = (SkinRTBuf && GPUScene.GetActiveSkinnedRTCount() > 0u) ? SkinRTBuf->GetBindlessIndex() : UINT32_MAX;
    U.SkinnedRTInstCount       = GPUScene.GetActiveSkinnedRTCount();
    U.DecalBufIdx              = (ActiveDB && !PackedDecals.empty()) ? ActiveDB->GetBindlessIndex() : UINT32_MAX;
    U.DecalCount               = static_cast<uint32>(PackedDecals.size());
    U.SkyTint                  = { 1.0f, 1.0f, 1.0f };
    U.CloudCoverage            = Scene.SkyAtmosphere.CloudCoverage;
    U.CloudDensity             = Scene.SkyAtmosphere.CloudDensity;
    U.WindSpeed                = Scene.SkyAtmosphere.WindSpeed;
    U.TimeSec                  = View.TimeSeconds;

    Builder.AddPass("PurePathTracingPass", {},
        { { OutHDR, ERHIAccess::UAVCompute },
          { LinearDepthTex, ERHIAccess::UAVCompute },
          { GuideAlbedo, ERHIAccess::UAVCompute },
          { GuideNormalDepth, ERHIAccess::UAVCompute },
          { GuideEmissive, ERHIAccess::UAVCompute },
          { GuideMotionVec, ERHIAccess::UAVCompute } },
        [this, ActiveUB, ActiveLB, ActiveDB, U,
         PackedLights = std::move(PackedLights),
         PackedDecals = std::move(PackedDecals),
         OutHDR, LinearDepthTex, GuideAlbedo, GuideNormalDepth, GuideEmissive, GuideMotionVec, W, H](FRDGPassExecuteContext& Ctx)
    {
        auto& Cmd = Ctx.RHICmdList;
        Cmd.UpdateBuffer(ActiveUB, &U, sizeof(U));
        if (!PackedLights.empty())
        {
            Cmd.UpdateBuffer(ActiveLB, PackedLights.data(), PackedLights.size() * sizeof(FDDGIPointLightGPU));
        }
        if (ActiveDB && !PackedDecals.empty())
        {
            Cmd.UpdateBuffer(ActiveDB, PackedDecals.data(), PackedDecals.size() * sizeof(FDecalEntryGPU));
        }
        Cmd.SetComputePipeline(PathTracingPSO);
        FPathTracingPC PC{};
        PC.UniformBufIdx        = ActiveUB->GetBindlessIndex();
        PC.OutHDRUavIdx         = Ctx.GetTexture(OutHDR)->GetBindlessUAVIndex();
        PC.OutDepthUavIdx       = Ctx.GetTexture(LinearDepthTex)->GetBindlessUAVIndex();
        PC.OutAlbedoRoughUavIdx = Ctx.GetTexture(GuideAlbedo)->GetBindlessUAVIndex();
        PC.OutNormalDepthUavIdx = Ctx.GetTexture(GuideNormalDepth)->GetBindlessUAVIndex();
        PC.OutEmissiveUavIdx    = Ctx.GetTexture(GuideEmissive)->GetBindlessUAVIndex();
        PC.OutMotionVecUavIdx   = Ctx.GetTexture(GuideMotionVec)->GetBindlessUAVIndex();
        Cmd.SetPushConstants(&PC, sizeof(PC));
        Cmd.Dispatch((W + 7u) / 8u, (H + 7u) / 8u, 1u);
    });

    if (DepthBlitPSO && OutSceneDepth)
    {
        Builder.AddPass("PurePathTracing_DepthBlit",
            { { LinearDepthTex, ERHIAccess::SRVGraphics } },
            { { SceneDepthD32, ERHIAccess::DSVWrite } },
            [this, LinearDepthTex, SceneDepthD32, W, H](FRDGPassExecuteContext& Ctx)
        {
            auto& Cmd = Ctx.RHICmdList;
            FRHIRenderingInfo Info;
            Info.RenderArea = { static_cast<int32>(W), static_cast<int32>(H) };
            Info.ColorAttachments = {};
            Info.DepthAttachment = { Ctx.GetTexture(SceneDepthD32), ELoadOp::Clear, EStoreOp::Store, 0.0f };
            Cmd.BeginRendering(Info);
            Cmd.SetViewport(0.0f, 0.0f, static_cast<float>(W), static_cast<float>(H));
            Cmd.SetScissor(0, 0, W, H);
            Cmd.SetGraphicsPipeline(DepthBlitPSO);
            FDepthBlitPC PC{};
            PC.DepthTexIdx = Ctx.GetTexture(LinearDepthTex)->GetBindlessIndex();
            PC.Width = W;
            PC.Height = H;
            Cmd.SetPushConstants(&PC, sizeof(PC));
            Cmd.Draw(3u, 1u, 0u, 0u);
            Cmd.EndRendering();
        });
    }

    return OutHDR;
}

FDirectRayTracingPass::FDirectRayTracingPass()
{
    Desc.TypeName = "DirectRayTracingPass";
    Desc.StageId = "RayTracingCore";
    Desc.DisplayName = LOCTEXT("Pass_DirectRT", "光追核心: 直接光线追踪 (Direct RT + RIS-NEE)");
    Desc.Category = LOCTEXT("Cat_PathTracing", "纯光追管线");
    Desc.BriefDescription = LOCTEXT("Pass_DirectRT_Brief",
        "仅发射主射线与直接光阴影射线（不含间接反弹），用于快速核对纯光追与光栅化管线的几何、法线、材质与阴影对齐。");
    Desc.Outputs = {
        { "PathTracingHDR", LOCTEXT("Pin_PTHDR", "路径追踪 HDR"), LOCTEXT("Pin_PTHDR_D", "直接光线性 HDR 输出"), EPassPinDirection::Output, EPassResourceKind::Texture2D, EPixelFormat::R16G16B16A16_SFLOAT }
    };
}

FPassMemoryFootprint FDirectRayTracingPass::GetMemoryFootprint(const FIntPoint& ViewportSize) const
{
    const uint64 Pixels = static_cast<uint64>(std::max(1, ViewportSize.X)) * static_cast<uint64>(std::max(1, ViewportSize.Y));
    FPassMemoryFootprint FP;
    FP.GpuTransientEstBytes = Pixels * 8ull;
    return FP;
}

FProgressiveAccumulationPass::FProgressiveAccumulationPass()
{
    Desc.TypeName = "ProgressiveAccumulationPass";
    Desc.StageId = "RayTracingAccumulation";
    Desc.DisplayName = LOCTEXT("Pass_PTAccum", "光追累积: FP32 无偏渐进累积");
    Desc.Category = LOCTEXT("Cat_PathTracing", "纯光追管线");
    Desc.BriefDescription = LOCTEXT("Pass_PTAccum_Brief",
        "使用独立 RGBA32F 缓冲对连续帧执行无偏算术平均累积；相机、场景、光源或参数变化时自动清零重积。");
    Desc.Inputs = {
        { "PathTracingHDR", LOCTEXT("Pin_PTHDR", "路径追踪 HDR"), LOCTEXT("Pin_PTHDR_D", "单帧线性 HDR"), EPassPinDirection::Input, EPassResourceKind::Texture2D, EPixelFormat::R16G16B16A16_SFLOAT }
    };
    Desc.Outputs = {
        { "AccumulatedHDR", LOCTEXT("Pin_AccumHDR", "累积 HDR 输出"), LOCTEXT("Pin_AccumHDR_D", "收敛后的线性 HDR 图像"), EPassPinDirection::Output, EPassResourceKind::Texture2D, EPixelFormat::R16G16B16A16_SFLOAT }
    };
    Desc.PrivateResources = {
        { "AccumTexture", LOCTEXT("Res_PTAccum", "FP32 渐进累积缓冲"), EPassResourceKind::Texture2D, "全分辨率 RGBA32F", 0, 16 * 1024 * 1024, true }
    };
}

FPassMemoryFootprint FProgressiveAccumulationPass::GetMemoryFootprint(const FIntPoint& ViewportSize) const
{
    const uint64 Pixels = static_cast<uint64>(std::max(1, ViewportSize.X)) * static_cast<uint64>(std::max(1, ViewportSize.Y));
    FPassMemoryFootprint FP;
    FP.GpuPersistentBytes = Pixels * 16ull; // RGBA32F
    FP.GpuTransientEstBytes = Pixels * 8ull; // RGBA16F
    return FP;
}

bool FProgressiveAccumulationPass::Initialize(FDynamicRHI& RHI)
{
    auto& SCM = FShaderCompilerManager::Get();
    const auto Out = SCM.CompileShader({ "/Features/PathTracing/ProgressiveAccumulation.usf", "MainCS", EShaderFrequency::Compute });
    if (!Out.bSuccess)
    {
        return false;
    }
    AccumPSO = RHI.CreateComputePipelineState(
        RHI.CreateShader(EShaderFrequency::Compute, Out.SpirvBytes, "MainCS", "PTAccum_CS"), "PTAccum_PSO");
    return AccumPSO != nullptr;
}

void FProgressiveAccumulationPass::ResetHistoryResources()
{
    AccumulatedFrames = 0;
    LastStateHash = 0;
    bFrozenThisFrame = false;
}

void FProgressiveAccumulationPass::Shutdown()
{
    ResetHistoryResources();
    AccumTexture.reset();
    CachedSize = { 0, 0 };
    bAccumInitialized = false;
    AccumPSO.reset();
}

bool FProgressiveAccumulationPass::EnsureAccumTexture(FDynamicRHI& RHI, uint32 W, uint32 H)
{
    if (AccumTexture && CachedSize.X == static_cast<int32>(W) && CachedSize.Y == static_cast<int32>(H))
    {
        return true;
    }
    AccumTexture.reset();
    FRHITextureDesc D;
    D.Width = W;
    D.Height = H;
    D.Depth = 1;
    D.MipLevels = 1;
    D.Format = EPixelFormat::R32G32B32A32_SFLOAT;
    D.Usage = ETextureUsageFlags::Storage | ETextureUsageFlags::Sampled;
    D.DebugName = "PathTracing_AccumRGBA32F";
    AccumTexture = RHI.CreateTexture2D(D);
    CachedSize = { static_cast<int32>(W), static_cast<int32>(H) };
    bAccumInitialized = false;
    AccumulatedFrames = 0;
    return AccumTexture != nullptr;
}

FRDGTextureHandle FProgressiveAccumulationPass::AddToRDG(
    FRDGBuilder& Builder,
    FRDGTextureHandle InputHDR,
    const FSceneView& View,
    uint64 StateHash)
{
    const uint32 W = static_cast<uint32>(std::max(1, View.ViewportSize.X));
    const uint32 H = static_cast<uint32>(std::max(1, View.ViewportSize.Y));

    FRDGTextureHandle OutHDR = Builder.CreateTexture("AccumulatedHDR",
        { W, H, 1, 1, EPixelFormat::R16G16B16A16_SFLOAT,
          ETextureUsageFlags::Storage | ETextureUsageFlags::Sampled | ETextureUsageFlags::RenderTarget });

    if (!GDynamicRHI || !AccumPSO || !InputHDR.IsValid() || !EnsureAccumTexture(*GDynamicRHI, W, H))
    {
        return InputHDR;
    }

    const bool bCamChanged = std::memcmp(LastViewProjUnjit.Data(), View.ViewProjMatrixUnjittered.Data(), sizeof(float) * 16) != 0;
    if (bCamChanged || StateHash != LastStateHash)
    {
        AccumulatedFrames = 0;
        LastStateHash = StateHash;
        LastViewProjUnjit = View.ViewProjMatrixUnjittered;
    }

    const uint32 FrameCount = AccumulatedFrames;
    const uint32 MaxFrames = MaxAccumFrames;
    bFrozenThisFrame = (MaxFrames > 0u && FrameCount >= MaxFrames);

    FRDGTextureHandle AccumH = Builder.RegisterExternalTexture(
        "PT_AccumRGBA32F", AccumTexture, bAccumInitialized ? ERHIAccess::UAVCompute : ERHIAccess::Unknown);
    Builder.QueueTextureExtraction(AccumH, ERHIAccess::UAVCompute);
    bAccumInitialized = true;

    Builder.AddPass("PurePathTracing_Accumulate",
        { { InputHDR, ERHIAccess::SRVCompute } },
        { { AccumH, ERHIAccess::UAVCompute }, { OutHDR, ERHIAccess::UAVCompute } },
        [this, InputHDR, AccumH, OutHDR, W, H, FrameCount, MaxFrames](FRDGPassExecuteContext& Ctx)
    {
        auto& Cmd = Ctx.RHICmdList;
        Cmd.SetComputePipeline(AccumPSO);
        FAccumPC PC{};
        PC.CurrHDRIdx   = Ctx.GetTexture(InputHDR)->GetBindlessIndex();
        PC.AccumUavIdx  = Ctx.GetTexture(AccumH)->GetBindlessUAVIndex();
        PC.OutHDRUavIdx = Ctx.GetTexture(OutHDR)->GetBindlessUAVIndex();
        PC.Width        = W;
        PC.Height       = H;
        PC.FrameCount   = FrameCount;
        PC.MaxFrames    = MaxFrames;
        Cmd.SetPushConstants(&PC, sizeof(PC));
        Cmd.Dispatch((W + 7u) / 8u, (H + 7u) / 8u, 1u);
    });

    if (MaxFrames == 0u || AccumulatedFrames < MaxFrames)
    {
        ++AccumulatedFrames;
    }
    return OutHDR;
}
