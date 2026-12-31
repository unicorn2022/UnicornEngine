#include "ClusteredDeferredLightingPass.h"
#include "DynamicRHI.h"
#include "ShaderCompiler.h"

namespace
{
    struct FClusterViewUniformLocal
    {
        float ViewMatrix[16];        //   0..63
        float InvProjMatrix[16];     //  64..127
        float InvViewProjMatrix[16]; // 128..191
        float CameraPos[3];          // 192..203
        float NearZ;                 // 204..207
        float DirLightDir[3];        // 208..219
        float FarZ;                  // 220..223
        float DirLightColor[3];      // 224..235
        float DirLightIntensity;     // 236..239
        uint32 ViewportWidth;        // 240..243
        uint32 ViewportHeight;       // 244..247
        uint32 PointLightCount;      // 248..251
        uint32 ShadowDataBufIdx;     // 252..255
    };
    static_assert(sizeof(FClusterViewUniformLocal) == 256, "FClusterViewUniformLocal must be 256 bytes");

    struct FGPUPointLight
    {
        float Position[3];
        float Radius;
        float Color[3];
        float Intensity;
        int32 ShadowSlot;
        uint32 Pad[3];
    };
    static_assert(sizeof(FGPUPointLight) == 48, "FGPUPointLight must be 48 bytes");

    struct FClusterBuildPC
    {
        uint32 ClusterViewBufIdx;
        uint32 ClusterAABBBufIdx;
        uint32 GridSizeX;
        uint32 GridSizeY;
        uint32 GridSizeZ;
    };

    struct FClusterCullPC
    {
        uint32 ClusterViewBufIdx;
        uint32 ClusterAABBBufIdx;
        uint32 PointLightBufIdx;
        uint32 LightGridBufIdx;
        uint32 LightIndexListBufIdx;
        uint32 LightCounterBufIdx;
        uint32 TotalClusters;
        uint32 MaxTotalIndices;
    };

    struct FClusterShadePC
    {
        uint32 ClusterViewBufIdx;
        uint32 PointLightBufIdx;
        uint32 LightGridBufIdx;
        uint32 LightIndexListBufIdx;
        uint32 GBufferAIdx;
        uint32 GBufferBIdx;
        uint32 GBufferCIdx;
        uint32 DepthIdx;
        uint32 SamplerIdx;
        uint32 SceneHDRUavIdx;
        uint32 GridSizeX;
        uint32 GridSizeY;
        uint32 GridSizeZ;
        uint32 bSuppressDiffuseIBL;
    };
}

FClusteredDeferredLightingPass::FClusteredDeferredLightingPass()
{
    Desc.TypeName = "ClusteredDeferredLightingPass";
    Desc.StageId = "DeferredLighting";
    Desc.DisplayName = LOCTEXT("Pass_ClusteredDef", "延迟光照阶段: 簇延迟光照 (16x9x24)");
    Desc.Category = LOCTEXT("Cat_Deferred", "延迟着色");
    Desc.BriefDescription = LOCTEXT("Pass_ClusteredDef_Brief",
        "将视锥对数划分为 16x9x24=3,456 个 Cluster，并行剔除最多 1024 盏动态点光源，单 Compute Pass 合成 CSM 方向光与全部局部光 PBR 着色。");
    Desc.Inputs = {
        { "GBuffer_AlbedoMetallic",  LOCTEXT("Pin_GBuffer_AlbedoMetallic", "基础色/金属度 (AlbedoMetallic)"), LOCTEXT("Pin_GBA_D", ""), EPassPinDirection::Input, EPassResourceKind::Texture2D, EPixelFormat::R8G8B8A8_UNORM },
        { "GBuffer_NormalRoughness", LOCTEXT("Pin_GBuffer_NormalRoughness", "法线/粗糙度/清漆 (NormalRoughness)"), LOCTEXT("Pin_GBB_D", ""), EPassPinDirection::Input, EPassResourceKind::Texture2D, EPixelFormat::R16G16B16A16_UNORM },
        { "GBuffer_EmissiveAO",      LOCTEXT("Pin_GBuffer_EmissiveAO", "自发光/AO (EmissiveAO)"), LOCTEXT("Pin_GBC_D", ""), EPassPinDirection::Input, EPassResourceKind::Texture2D, EPixelFormat::R16G16B16A16_SFLOAT },
        { "SceneDepth",  LOCTEXT("Pin_Depth", "场景深度 (D32F)"),        LOCTEXT("Pin_Depth_D", ""), EPassPinDirection::Input, EPassResourceKind::Texture2D, EPixelFormat::D32_SFLOAT },
        { "ShadowAtlas", LOCTEXT("Pin_ShadowAtlas", "CSM 阴影图集"),     LOCTEXT("Pin_ShadowAtlas_D", ""), EPassPinDirection::Input, EPassResourceKind::Texture2D, EPixelFormat::D32_SFLOAT }
    };
    Desc.Outputs = {
        { "SceneColorHDR", LOCTEXT("Pin_HDR", "高动态光照颜色 (HDR)"), LOCTEXT("Pin_HDR_D", "线性 HDR 场景颜色"), EPassPinDirection::Output, EPassResourceKind::Texture2D, EPixelFormat::R16G16B16A16_SFLOAT }
    };
    Desc.PrivateResources = {
        { "ClusterAABB",    LOCTEXT("Res_CAABB", "Cluster 视空间 AABB"), EPassResourceKind::Buffer, "3456x32B SSBO", 0, TotalClusters * 32ull, true },
        { "LightGrid/List", LOCTEXT("Res_LGrid", "光源网格与索引列表"),  EPassResourceKind::Buffer, "3456x64 索引",  0, MaxTotalLightIndices * 4ull + TotalClusters * 8ull, true }
    };
}

FPassMemoryFootprint FClusteredDeferredLightingPass::GetMemoryFootprint(const FIntPoint& ViewportSize) const
{
    const uint64 Pixels = static_cast<uint64>(ViewportSize.X) * static_cast<uint64>(ViewportSize.Y);
    FPassMemoryFootprint FP;
    FP.CpuPersistentBytes = 0;
    FP.GpuPersistentBytes =
        TotalClusters * 32ull +
        TotalClusters * 8ull +
        MaxTotalLightIndices * 4ull +
        GMaxFramesInFlight * (sizeof(FClusterViewUniformLocal) + MaxPointLights * sizeof(FGPUPointLight));
    FP.GpuTransientEstBytes = Pixels * 8; // RGBA16F
    return FP;
}

bool FClusteredDeferredLightingPass::Initialize(FDynamicRHI& RHI)
{
    PointSampler = RHI.CreateSampler({ ESamplerFilter::Nearest, ESamplerAddressMode::ClampToEdge, 1.0f });

    auto& SCM = FShaderCompilerManager::Get();
    const auto BuildOut = SCM.CompileShader({ "/Features/DeferredLighting/Clustered/ClusterBuildAABB.usf", "MainCS", EShaderFrequency::Compute });
    const auto CullOut  = SCM.CompileShader({ "/Features/DeferredLighting/Clustered/ClusterLightCull.usf", "MainCS", EShaderFrequency::Compute });
    const auto ShadeOut = SCM.CompileShader({ "/Features/DeferredLighting/Clustered/ClusteredDeferredLighting.usf", "MainCS", EShaderFrequency::Compute });

    if (!BuildOut.bSuccess || !CullOut.bSuccess || !ShadeOut.bSuccess)
    {
        return false;
    }

    BuildAABBPSO = RHI.CreateComputePipelineState(
        RHI.CreateShader(EShaderFrequency::Compute, BuildOut.SpirvBytes, "MainCS", "Clustered_BuildAABB_CS"), "Clustered_BuildAABB_PSO");
    LightCullPSO = RHI.CreateComputePipelineState(
        RHI.CreateShader(EShaderFrequency::Compute, CullOut.SpirvBytes,  "MainCS", "Clustered_LightCull_CS"), "Clustered_LightCull_PSO");
    ShadePSO = RHI.CreateComputePipelineState(
        RHI.CreateShader(EShaderFrequency::Compute, ShadeOut.SpirvBytes, "MainCS", "Clustered_Shade_CS"), "Clustered_Shade_PSO");

    ClusterAABBBuffer = RHI.CreateBuffer(
        { TotalClusters * 32ull, 32, EBufferUsageFlags::StorageBuffer, "Clustered_AABB" });
    LightGridBuffer = RHI.CreateBuffer(
        { TotalClusters * 8ull, 8, EBufferUsageFlags::StorageBuffer, "Clustered_LightGrid" });
    LightIndexListBuffer = RHI.CreateBuffer(
        { MaxTotalLightIndices * 4ull, 4, EBufferUsageFlags::StorageBuffer, "Clustered_LightIndexList" });
    LightIndexCounterBuffer = RHI.CreateBuffer(
        { 16, 4, EBufferUsageFlags::StorageBuffer, "Clustered_LightIndexCounter" });

    for (uint32 i = 0; i < GMaxFramesInFlight; ++i)
    {
        ClusterViewBuffers[i] = RHI.CreateBuffer(
            { sizeof(FClusterViewUniformLocal), sizeof(FClusterViewUniformLocal),
              EBufferUsageFlags::StorageBuffer | EBufferUsageFlags::CpuVisible,
              FString("Clustered_View_") + std::to_string(i) });
        PointLightBuffers[i] = RHI.CreateBuffer(
            { MaxPointLights * sizeof(FGPUPointLight), sizeof(FGPUPointLight),
              EBufferUsageFlags::StorageBuffer | EBufferUsageFlags::CpuVisible,
              FString("Clustered_PointLights_") + std::to_string(i) });
    }

    return BuildAABBPSO && LightCullPSO && ShadePSO && PointSampler &&
           ClusterAABBBuffer && LightGridBuffer && LightIndexListBuffer && LightIndexCounterBuffer &&
           ClusterViewBuffers[0] && PointLightBuffers[0];
}

void FClusteredDeferredLightingPass::Shutdown()
{
    for (uint32 i = 0; i < GMaxFramesInFlight; ++i)
    {
        ClusterViewBuffers[i].reset();
        PointLightBuffers[i].reset();
    }
    LightIndexCounterBuffer.reset();
    LightIndexListBuffer.reset();
    LightGridBuffer.reset();
    ClusterAABBBuffer.reset();
    ShadePSO.reset();
    LightCullPSO.reset();
    BuildAABBPSO.reset();
    PointSampler.reset();
    bClusterAABBCacheValid = false;
    CachedWidth = 0;
    CachedHeight = 0;
    CachedNearZ = 0.0f;
    CachedFarZ = 0.0f;
    CachedProj00 = 0.0f;
    CachedProj11 = 0.0f;
    AABBCacheRebuildCount = 0;
}

FRDGTextureHandle FClusteredDeferredLightingPass::AddToRDG(
    FRDGBuilder& Builder,
    const FGBufferTargets& GBuffer,
    const FScene& Scene,
    const FSceneView& View,
    const FCascadedShadowData* ShadowData,
    bool bSuppressDiffuseIBL,
    uint64 FrameIndex)
{
    const uint32 W = static_cast<uint32>(std::max(1, View.ViewportSize.X));
    const uint32 H = static_cast<uint32>(std::max(1, View.ViewportSize.Y));

    FRDGTextureHandle SceneHDR = Builder.CreateTexture("SceneColorHDR",
        { W, H, 1, 1, EPixelFormat::R16G16B16A16_SFLOAT,
          ETextureUsageFlags::Storage | ETextureUsageFlags::Sampled | ETextureUsageFlags::RenderTarget });

    const uint32 Slot = static_cast<uint32>(FrameIndex % GMaxFramesInFlight);
    FrameSlot = Slot;
    FRHIBufferRef ActiveViewBuf = ClusterViewBuffers[Slot];
    FRHIBufferRef ActiveLightBuf = PointLightBuffers[Slot];

    // Pack point lights for GPU-synchronized upload on RHIThread
    const uint32 LightCount = static_cast<uint32>(std::min<size_t>(Scene.PointLights.size(), MaxPointLights));
    TArray<FGPUPointLight> PackedLights(LightCount);
    for (uint32 i = 0; i < LightCount; ++i)
    {
        const auto& Src = Scene.PointLights[i];
        PackedLights[i].Position[0] = Src.Position.X;
        PackedLights[i].Position[1] = Src.Position.Y;
        PackedLights[i].Position[2] = Src.Position.Z;
        PackedLights[i].Radius = Src.Radius;
        PackedLights[i].Color[0] = Src.Color.X;
        PackedLights[i].Color[1] = Src.Color.Y;
        PackedLights[i].Color[2] = Src.Color.Z;
        PackedLights[i].Intensity = Src.Intensity;
        PackedLights[i].ShadowSlot = ShadowData ? ShadowData->GetPointShadowSlot(i) : -1;
        PackedLights[i].Pad[0] = 0; PackedLights[i].Pad[1] = 0; PackedLights[i].Pad[2] = 0;
    }

    FRHIBufferRef ShadowDataBuf;
    TArray<FRDGTextureUsage> ShadeReads = {
        { GBuffer.GBufferA,   ERHIAccess::SRVCompute },
        { GBuffer.GBufferB,   ERHIAccess::SRVCompute },
        { GBuffer.GBufferC,   ERHIAccess::SRVCompute },
        { GBuffer.SceneDepth, ERHIAccess::SRVCompute }
    };
    if (ShadowData && ShadowData->ShadowAtlas.IsValid() && ShadowData->ShadowDataBuffer)
    {
        ShadeReads.push_back({ ShadowData->ShadowAtlas, ERHIAccess::SRVCompute });
        if (ShadowData->LocalShadowAtlas.IsValid())
        {
            ShadeReads.push_back({ ShadowData->LocalShadowAtlas, ERHIAccess::SRVCompute });
        }
        ShadowDataBuf = ShadowData->ShadowDataBuffer;
    }

    // Upload view + directional light uniform
    FClusterViewUniformLocal ViewGPU{};
    const FMatrix InvProj = View.ProjMatrix.Inverted();
    std::memcpy(ViewGPU.ViewMatrix, View.ViewMatrix.Data(), sizeof(ViewGPU.ViewMatrix));
    std::memcpy(ViewGPU.InvProjMatrix, InvProj.Data(), sizeof(ViewGPU.InvProjMatrix));
    std::memcpy(ViewGPU.InvViewProjMatrix, View.InvViewProjMatrix.Data(), sizeof(ViewGPU.InvViewProjMatrix));
    ViewGPU.CameraPos[0] = View.CameraPosition.X;
    ViewGPU.CameraPos[1] = View.CameraPosition.Y;
    ViewGPU.CameraPos[2] = View.CameraPosition.Z;
    ViewGPU.NearZ = View.NearZ;
    const FVector LightDir = (-Scene.DirectionalLight.Direction).GetSafeNormal();
    ViewGPU.DirLightDir[0] = LightDir.X;
    ViewGPU.DirLightDir[1] = LightDir.Y;
    ViewGPU.DirLightDir[2] = LightDir.Z;
    ViewGPU.FarZ = View.FarZ;
    ViewGPU.DirLightColor[0] = Scene.DirectionalLight.Color.X;
    ViewGPU.DirLightColor[1] = Scene.DirectionalLight.Color.Y;
    ViewGPU.DirLightColor[2] = Scene.DirectionalLight.Color.Z;
    ViewGPU.DirLightIntensity = Scene.DirectionalLight.Intensity;
    ViewGPU.ViewportWidth = W;
    ViewGPU.ViewportHeight = H;
    ViewGPU.PointLightCount = LightCount;
    ViewGPU.ShadowDataBufIdx = ShadowDataBuf ? ShadowDataBuf->GetBindlessIndex() : UINT32_MAX;

    const uint32 ClusterGroups = (TotalClusters + 63u) / 64u;

    const float Proj00 = View.ProjMatrix.M[0][0];
    const float Proj11 = View.ProjMatrix.M[1][1];
    const bool bNeedRebuildAABB =
        !bClusterAABBCacheValid ||
        CachedWidth != W || CachedHeight != H ||
        std::abs(CachedNearZ - View.NearZ) > 1e-5f ||
        std::abs(CachedFarZ - View.FarZ) > 1e-5f ||
        std::abs(CachedProj00 - Proj00) > 1e-5f ||
        std::abs(CachedProj11 - Proj11) > 1e-5f;

    // Register persistent clustered buffers as first-class RDG resources for automatic RAW/WAW/WAR barriers
    FRDGBufferHandle AABBBufH = Builder.RegisterExternalBuffer("Clustered_AABBs", ClusterAABBBuffer, ERHIAccess::SRVCompute);
    FRDGBufferHandle GridBufH = Builder.RegisterExternalBuffer("Clustered_LightGrid", LightGridBuffer, ERHIAccess::SRVCompute);
    FRDGBufferHandle IdxListBufH = Builder.RegisterExternalBuffer("Clustered_LightIndexList", LightIndexListBuffer, ERHIAccess::SRVCompute);

    if (bNeedRebuildAABB)
    {
        CachedWidth = W;
        CachedHeight = H;
        CachedNearZ = View.NearZ;
        CachedFarZ = View.FarZ;
        CachedProj00 = Proj00;
        CachedProj11 = Proj11;
        bClusterAABBCacheValid = true;
        ++AABBCacheRebuildCount;

        UNICORN_LOG(LogRDG, Display,
            "Cluster AABB 缓存重建 (#%u): %ux%ux%u (Viewport=%ux%u, Near=%.1f, Far=%.1f)",
            AABBCacheRebuildCount, GridSizeX, GridSizeY, GridSizeZ, W, H, View.NearZ, View.FarZ);

        // ------------------------------------------------------------------------
        // Pass 1: Build 16x9x24 Cluster View-Space AABBs (cached across frames)
        // ------------------------------------------------------------------------
        Builder.AddPass("Clustered_BuildAABB", {}, {}, {},
            { { AABBBufH, ERHIAccess::UAVCompute } },
            [this, ActiveViewBuf, ViewGPU, ClusterGroups](FRDGPassExecuteContext& Ctx)
        {
            auto& Cmd = Ctx.RHICmdList;
            Cmd.UpdateBuffer(ActiveViewBuf, &ViewGPU, sizeof(ViewGPU));
            Cmd.SetComputePipeline(BuildAABBPSO);
            FClusterBuildPC PC{
                ActiveViewBuf->GetBindlessIndex(),
                ClusterAABBBuffer->GetBindlessIndex(),
                GridSizeX, GridSizeY, GridSizeZ
            };
            Cmd.SetPushConstants(&PC, sizeof(PC));
            Cmd.Dispatch(ClusterGroups, 1u, 1u);
        }, /*bNeverCull=*/true);
    }

    // ------------------------------------------------------------------------
    // Pass 2: Parallel Cluster Light Culling
    // ------------------------------------------------------------------------
    Builder.AddPass("Clustered_LightCull", {}, {},
        { { AABBBufH, ERHIAccess::SRVCompute } },
        { { GridBufH, ERHIAccess::UAVCompute }, { IdxListBufH, ERHIAccess::UAVCompute } },
        [this, ActiveViewBuf, ViewGPU, ActiveLightBuf, PackedLights = std::move(PackedLights), ClusterGroups, bNeedRebuildAABB](FRDGPassExecuteContext& Ctx)
    {
        auto& Cmd = Ctx.RHICmdList;
        if (!bNeedRebuildAABB)
        {
            Cmd.UpdateBuffer(ActiveViewBuf, &ViewGPU, sizeof(ViewGPU));
        }
        if (!PackedLights.empty())
        {
            Cmd.UpdateBuffer(ActiveLightBuf, PackedLights.data(), PackedLights.size() * sizeof(FGPUPointLight));
        }
        Cmd.TransitionBuffer(LightIndexCounterBuffer, ERHIAccess::UAVCompute, ERHIAccess::CopyDst);
        Cmd.FillBuffer(LightIndexCounterBuffer, 0, 4, 0);
        Cmd.TransitionBuffer(LightIndexCounterBuffer, ERHIAccess::CopyDst, ERHIAccess::UAVCompute);

        Cmd.SetComputePipeline(LightCullPSO);
        FClusterCullPC PC{
            ActiveViewBuf->GetBindlessIndex(),
            ClusterAABBBuffer->GetBindlessIndex(),
            ActiveLightBuf->GetBindlessIndex(),
            LightGridBuffer->GetBindlessIndex(),
            LightIndexListBuffer->GetBindlessIndex(),
            LightIndexCounterBuffer->GetBindlessIndex(),
            TotalClusters,
            MaxTotalLightIndices
        };
        Cmd.SetPushConstants(&PC, sizeof(PC));
        Cmd.Dispatch(ClusterGroups, 1u, 1u);
    }, /*bNeverCull=*/true);

    // ------------------------------------------------------------------------
    // Pass 3: Single-Pass Clustered Deferred PBR Shading (+ CSM Shadow)
    // ------------------------------------------------------------------------
    Builder.AddPass("Clustered_DeferredLighting", ShadeReads, { { SceneHDR, ERHIAccess::UAVCompute } },
        { { GridBufH, ERHIAccess::SRVCompute }, { IdxListBufH, ERHIAccess::SRVCompute } }, {},
        [this, GBuffer, SceneHDR, ActiveViewBuf, ActiveLightBuf, W, H, bSuppressDiffuseIBL](FRDGPassExecuteContext& Ctx)
    {
        auto& Cmd = Ctx.RHICmdList;

        Cmd.SetComputePipeline(ShadePSO);
        FClusterShadePC PC{};
        PC.ClusterViewBufIdx    = ActiveViewBuf->GetBindlessIndex();
        PC.PointLightBufIdx     = ActiveLightBuf->GetBindlessIndex();
        PC.LightGridBufIdx      = LightGridBuffer->GetBindlessIndex();
        PC.LightIndexListBufIdx = LightIndexListBuffer->GetBindlessIndex();
        PC.GBufferAIdx          = Ctx.GetTexture(GBuffer.GBufferA)->GetBindlessIndex();
        PC.GBufferBIdx          = Ctx.GetTexture(GBuffer.GBufferB)->GetBindlessIndex();
        PC.GBufferCIdx          = Ctx.GetTexture(GBuffer.GBufferC)->GetBindlessIndex();
        PC.DepthIdx             = Ctx.GetTexture(GBuffer.SceneDepth)->GetBindlessIndex();
        PC.SamplerIdx           = PointSampler->GetBindlessIndex();
        PC.SceneHDRUavIdx       = Ctx.GetTexture(SceneHDR)->GetBindlessUAVIndex();
        PC.GridSizeX            = GridSizeX;
        PC.GridSizeY            = GridSizeY;
        PC.GridSizeZ            = GridSizeZ;
        PC.bSuppressDiffuseIBL  = bSuppressDiffuseIBL ? 1u : 0u;

        Cmd.SetPushConstants(&PC, sizeof(PC));
        Cmd.Dispatch((W + 7u) / 8u, (H + 7u) / 8u, 1u);
    });

    return SceneHDR;
}
