#include "RenderPipeline.h"
#include "DynamicRHI.h"
#include "RenderingThread.h"
#include "Misc/Paths.h"

void FRenderViewportState::Reset()
{
    for (uint32 i = 0; i < 2; ++i)
    {
        CompositeHistory[i].reset();
        bCompositeHistoryValid[i] = false;
    }
    CompositeHistoryIdx = 0;
    CachedCompositeSize = { 0, 0 };
}

void FRenderViewportState::EnsureCompositeHistory(uint32 W, uint32 H)
{
    if (CompositeHistory[0] && CompositeHistory[1] &&
        CachedCompositeSize.X == static_cast<int32>(W) &&
        CachedCompositeSize.Y == static_cast<int32>(H))
    {
        return;
    }
    Reset();
    if (!GDynamicRHI) return;

    FRHITextureDesc D;
    D.Width = W;
    D.Height = H;
    D.Depth = 1;
    D.MipLevels = 1;
    D.Format = EPixelFormat::R16G16B16A16_SFLOAT;
    D.Usage = ETextureUsageFlags::Storage | ETextureUsageFlags::Sampled | ETextureUsageFlags::RenderTarget;
    for (uint32 i = 0; i < 2; ++i)
    {
        D.DebugName = FString("CompositeHDR_History_") + std::to_string(i);
        CompositeHistory[i] = GDynamicRHI->CreateTexture2D(D);
    }
    CachedCompositeSize = { static_cast<int32>(W), static_cast<int32>(H) };
    CompositeHistoryIdx = 0;
}

bool FRenderPipeline::Initialize(FDynamicRHI& RHI, EPixelFormat FinalOutputFormat)
{
    if (!SkeletalSkinningPass.Initialize(RHI) ||
        !VegetationPass.Initialize(RHI) ||
        !ForwardVisPass.Initialize(RHI) ||
        !GPUDrivenVisPass.Initialize(RHI) ||
        !DeferredDecalPass.Initialize(RHI) ||
        !CascadedShadowPass.Initialize(RHI) ||
        !VirtualShadowMapPass.Initialize(RHI) ||
        !MegaLightsPass.Initialize(RHI) ||
        !DynamicWindPass.Initialize(RHI) ||
        !TSRPass.Initialize(RHI) ||
        !StdDeferredPass.Initialize(RHI) ||
        !ClusteredDeferredPass.Initialize(RHI) ||
        !SSGIPass.Initialize(RHI) ||
        !DDGIPass.Initialize(RHI) ||
        !ReSTIRGIPass.Initialize(RHI) ||
        !SVGFDenoiserPass.Initialize(RHI) ||
        !ReLAXDenoiserPass.Initialize(RHI) ||
        !BilateralDenoiserPass.Initialize(RHI) ||
        !DLRRPass.Initialize(RHI) ||
        !SpecularReflectionPass.Initialize(RHI) ||
        !LightingCompositePass.Initialize(RHI) ||
        !SkyAndCloudPass.Initialize(RHI) ||
        !TranslucencyPass.Initialize(RHI) ||
        !ParticleAndBillboardPass.Initialize(RHI) ||
        !TAAPass.Initialize(RHI) ||
        !DLSSPass.Initialize(RHI) ||
        !UnbiasedPathTracerPass.Initialize(RHI) ||
        !ReSTIRPTPass.Initialize(RHI) ||
        !ProgressiveAccumPass.Initialize(RHI) ||
        !RayTracingSVGFDenoiserPass.Initialize(RHI) ||
        !RayTracingReBLURDenoiserPass.Initialize(RHI) ||
        !RayTracingDLRRDenoiserPass.Initialize(RHI) ||
        !AccumulationDoFPass.Initialize(RHI) ||
        !AutoExposurePass.Initialize(RHI) ||
        !SPDBloomPass.Initialize(RHI) ||
        !ToneMapPass.Initialize(RHI, FinalOutputFormat) ||
        !PinInspectPass.Initialize(RHI, FinalOutputFormat))
    {
        UNICORN_LOG(LogRDG, Error, "FRenderPipeline 渲染 Pass 初始化失败");
        Shutdown();
        return false;
    }

    HybridGIPass.BindSubPasses(&SSGIPass, &DDGIPass);
    RegisterAllStages();
    RegisterBuiltinPasses();
    RegisterBuiltinExecutors();

    const FString DefaultGraphPath = FPaths::ContentDir() + "/Engine/RenderGraphs/Default.ugraph";
    if (!GraphAsset.LoadFromFile(DefaultGraphPath))
    {
        ResetDefaultGraph();
    }
    else if (!GraphAsset.HasStage("TemporalAA"))
    {
        GraphAsset.EnsureStageEntry("TemporalAA", DLSSPass.IsHardwareActive() ? "DLSSPass" : "TAAPass", 2560.0f, 210.0f);
        float PX = 0.0f, PY = 0.0f;
        if (GraphAsset.GetStagePos("PostProcess", PX, PY) && PX < 2800.0f)
        {
            GraphAsset.SetStagePos("PostProcess", 2840.0f, PY);
        }
    }
    // Backward-compatible migration: move legacy GIDenoiser=DLRRDenoiserPass to TemporalAA=DLRRDenoiserPass
    if (GraphAsset.GetStageImpl("GIDenoiser") == "DLRRDenoiserPass")
    {
        if (DLRRPass.IsHardwareActive())
        {
            GraphAsset.SetStageImpl("TemporalAA", "DLRRDenoiserPass");
            GraphAsset.SetStageImpl("GIDenoiser", "NullRenderPass");
        }
        else
        {
            GraphAsset.SetStageImpl("GIDenoiser", "SVGFDenoiserPass");
        }
    }
    if (GraphAsset.GetStageImpl("TemporalAA") == "DLRRDenoiserPass")
    {
        if (DLRRPass.IsHardwareActive())
        {
            const FString CurGI = GraphAsset.GetStageImpl("GIDenoiser");
            if (CurGI != "NullRenderPass")
            {
                if (!CurGI.empty() && CurGI != "DLRRDenoiserPass")
                {
                    LastTraditionalGIDenoiser = CurGI;
                }
                GraphAsset.SetStageImpl("GIDenoiser", "NullRenderPass");
            }
        }
        else
        {
            GraphAsset.SetStageImpl("TemporalAA", DLSSPass.IsHardwareActive() ? "DLSSPass" : "TAAPass");
            if (GraphAsset.GetStageImpl("GIDenoiser") == "NullRenderPass")
            {
                GraphAsset.SetStageImpl("GIDenoiser", LastTraditionalGIDenoiser);
            }
        }
    }
    else if (GraphAsset.GetStageImpl("TemporalAA") == "DLSSPass" && !DLSSPass.IsHardwareActive())
    {
        GraphAsset.SetStageImpl("TemporalAA", "TAAPass");
    }

    GraphAsset.EnsureStageEntry("DynamicWind",            "DynamicWindPass",        40.0f,  380.0f);
    GraphAsset.EnsureStageEntry("GPUSceneUpdate",         "GPUSceneSyncPass",       320.0f, 200.0f);
    GraphAsset.EnsureStageEntry("SpecularReflection",     "SpecularReflectionPass", 1440.0f, 80.0f);
    GraphAsset.EnsureStageEntry("ParticleSimulation",     "ParticleSimulationPass", 2000.0f, 460.0f);
    GraphAsset.EnsureStageEntry("AccumulationDoF",        "AccumulationDoFPass",    3120.0f, 210.0f);
    GraphAsset.EnsureStageEntry("EyeAdaptation",          "AutoExposurePass",       3400.0f, 80.0f);
    GraphAsset.EnsureStageEntry("SPDBloom",               "SPDBloomPass",           3400.0f, 340.0f);
    GraphAsset.EnsureStageEntry("RayTracingCore",         "ReSTIRPTPass",           600.0f, 200.0f);
    GraphAsset.EnsureStageEntry("RayTracingAccumulation", "ProgressiveAccumulationPass", 880.0f, 200.0f);
    GraphAsset.EnsureStageEntry("RayTracingDenoiser",     "RayTracingSVGFDenoiserPass", 1160.0f, 200.0f);
    {
        const auto CurEdges = GraphAsset.SnapshotEdges();
        auto HasEdgeTo = [&](const char* StageId)
        {
            for (const auto& E : CurEdges)
            {
                if (E.ToStage == StageId || E.FromStage == StageId) return true;
            }
            return false;
        };
        if (!HasEdgeTo("GPUSceneUpdate") || !HasEdgeTo("SpecularReflection") ||
            !HasEdgeTo("SPDBloom") || !HasEdgeTo("EyeAdaptation") || !HasEdgeTo("AccumulationDoF"))
        {
            GraphAsset.SetEdges(FRenderGraphAsset::BuildDefaultEdges(GraphAsset.GetPipelineMode()));
        }
    }
    bInitialized = true;
    return true;
}

void FRenderPipeline::ResetHistoryResources()
{
    if (FRenderThread::Get().IsRunning() && !FRenderThread::Get().IsInRenderThread())
    {
        bPendingHistoryReset.store(true, std::memory_order_release);
        return;
    }
    ResetHistoryResources_RenderThread();
}

void FRenderPipeline::ResetHistoryResources_RenderThread()
{
    SkeletalSkinningPass.ResetHistoryResources();
    DynamicWindPass.ResetHistoryResources();
    VirtualShadowMapPass.ResetHistoryResources();
    MegaLightsPass.ResetHistoryResources();
    TSRPass.ResetHistoryResources();
    ReSTIRGIPass.ResetHistoryResources();
    SVGFDenoiserPass.ResetHistoryResources();
    ReLAXDenoiserPass.ResetHistoryResources();
    LightingCompositePass.ResetHistoryResources();
    SpecularReflectionPass.ResetHistoryResources();
    AutoExposurePass.ResetHistoryResources();
    TAAPass.ResetHistoryResources();
    ProgressiveAccumPass.ResetHistoryResources();
    RayTracingSVGFDenoiserPass.ResetHistoryResources();
    RayTracingReBLURDenoiserPass.ResetHistoryResources();
    ReSTIRPTPass.ResetHistoryResources();
    for (auto& [Id, State] : ViewportStates)
    {
        State.Reset();
    }
    ViewportStates.clear();
}

void FRenderPipeline::Shutdown()
{
    bPendingHistoryReset.store(false, std::memory_order_release);
    ResetHistoryResources_RenderThread();
    PinInspectPass.Shutdown();
    ToneMapPass.Shutdown();
    SPDBloomPass.Shutdown();
    AutoExposurePass.Shutdown();
    AccumulationDoFPass.Shutdown();
    RayTracingDLRRDenoiserPass.Shutdown();
    RayTracingReBLURDenoiserPass.Shutdown();
    RayTracingSVGFDenoiserPass.Shutdown();
    ProgressiveAccumPass.Shutdown();
    ReSTIRPTPass.Shutdown();
    UnbiasedPathTracerPass.Shutdown();
    DLSSPass.Shutdown();
    TAAPass.Shutdown();
    ParticleAndBillboardPass.Shutdown();
    TranslucencyPass.Shutdown();
    SkyAndCloudPass.Shutdown();
    LightingCompositePass.Shutdown();
    SpecularReflectionPass.Shutdown();
    DLRRPass.Shutdown();
    BilateralDenoiserPass.Shutdown();
    ReLAXDenoiserPass.Shutdown();
    SVGFDenoiserPass.Shutdown();
    ReSTIRGIPass.Shutdown();
    DDGIPass.Shutdown();
    SSGIPass.Shutdown();
    ClusteredDeferredPass.Shutdown();
    StdDeferredPass.Shutdown();
    TSRPass.Shutdown();
    DynamicWindPass.Shutdown();
    MegaLightsPass.Shutdown();
    VirtualShadowMapPass.Shutdown();
    CascadedShadowPass.Shutdown();
    DeferredDecalPass.Shutdown();
    GPUDrivenVisPass.Shutdown();
    ForwardVisPass.Shutdown();
    VegetationPass.Shutdown();
    SkeletalSkinningPass.Shutdown();
    NullPasses.clear();
    PassRegistry.clear();
    PassTimestampNames.clear();
    StageExecutors.clear();
    bInitialized = false;
}

void FRenderPipeline::RegisterPassInstance(const FString& TypeName, FRenderPass* Pass, TArray<FString> TimestampNames)
{
    if (!Pass || TypeName.empty())
    {
        return;
    }
    PassRegistry[TypeName] = Pass;
    PassTimestampNames[TypeName] = std::move(TimestampNames);
}

void FRenderPipeline::RegisterStageExecutor(const FString& StageId, FStageExecuteFn Executor)
{
    if (!StageId.empty() && Executor)
    {
        StageExecutors[StageId] = std::move(Executor);
    }
}

void FRenderPipeline::RegisterCustomStage(
    const FRenderStageSlot& Slot,
    FRenderPass* Pass,
    FStageExecuteFn Executor,
    float DefaultPosX,
    float DefaultPosY,
    TArray<FString> TimestampNames)
{
    FRenderStageRegistry::Get().RegisterStageSlot(Slot);
    NullPasses.emplace(Slot.StageId, std::make_unique<FNullRenderPass>(Slot.StageId));
    if (Pass)
    {
        const FString ImplName = !Slot.DefaultPassTypeName.empty() ? Slot.DefaultPassTypeName : Pass->GetDesc().TypeName;
        RegisterPassInstance(ImplName, Pass, std::move(TimestampNames));
        GraphAsset.EnsureStageEntry(Slot.StageId, ImplName, DefaultPosX, DefaultPosY);
    }
    RegisterStageExecutor(Slot.StageId, std::move(Executor));
}

void FRenderPipeline::RegisterAllStages()
{
    auto& Reg = FRenderStageRegistry::Get();
    Reg.Clear();
    NullPasses.clear();
    PassRegistry.clear();
    PassTimestampNames.clear();
    StageExecutors.clear();

    auto AddStage = [&](const FString& Id, FText Name, bool bAllowNull, EPipelineDomain Domain, const FString& DefaultImpl, TArray<FString> Impls, uint32 TierIdx, ERHIQueueType Queue)
    {
        FRenderStageSlot Slot;
        Slot.StageId = Id;
        Slot.DisplayName = Name;
        Slot.bAllowNullImplementation = bAllowNull;
        Slot.Domain = Domain;
        Slot.DefaultPassTypeName = DefaultImpl;
        Slot.AvailablePassTypeNames = std::move(Impls);
        Slot.TierIndex = TierIdx;
        Slot.PreferredQueue = Queue;
        Reg.RegisterStageSlot(Slot);
        NullPasses.emplace(Id, std::make_unique<FNullRenderPass>(Id));
    };

    AddStage("SkeletalSkinning",       LOCTEXT("Stage_Skinning", "骨骼蒙皮阶段"),           true,  EPipelineDomain::Shared,        "SkeletalSkinningPass",         { "SkeletalSkinningPass" }, 1, ERHIQueueType::Graphics);
    AddStage("DynamicWind",            LOCTEXT("Stage_DynamicWind", "物理风场阶段"),        true,  EPipelineDomain::Shared,        "DynamicWindPass",              { "DynamicWindPass" }, 1, ERHIQueueType::AsyncCompute);
    AddStage("GPUSceneUpdate",         LOCTEXT("Stage_GPUScene", "GPU 场景同步阶段"),       false, EPipelineDomain::Shared,        "GPUSceneSyncPass",             { "GPUSceneSyncPass" }, 2, ERHIQueueType::Graphics);
    AddStage("Visibility",             LOCTEXT("Stage_Visibility", "可见性阶段"),           false, EPipelineDomain::Rasterization, "GPUDrivenVisibilityPass",      { "GPUDrivenVisibilityPass", "ForwardVisibilityPass" }, 3, ERHIQueueType::Graphics);
    AddStage("Shadow",                 LOCTEXT("Stage_Shadow", "阴影阶段"),                 true,  EPipelineDomain::Rasterization, "CascadedShadowPass",           { "CascadedShadowPass", "VirtualShadowMapPass" }, 3, ERHIQueueType::Graphics);
    AddStage("DeferredDecal",          LOCTEXT("Stage_Decal", "延迟贴花阶段"),              true,  EPipelineDomain::Shared,        "DeferredDecalPass",            { "DeferredDecalPass" }, 4, ERHIQueueType::Graphics);
    AddStage("DeferredLighting",       LOCTEXT("Stage_DeferredLighting", "延迟光照阶段"),   false, EPipelineDomain::Rasterization, "ClusteredDeferredLightingPass",{ "ClusteredDeferredLightingPass", "MegaLightsPass", "StandardDeferredLightingPass" }, 5, ERHIQueueType::Graphics);
    AddStage("GlobalIllumination",     LOCTEXT("Stage_GlobalIllumination", "全局光照阶段"), true,  EPipelineDomain::Rasterization, "ReSTIRGIPass",                  { "ReSTIRGIPass", "HybridGIPass", "SSGIPass", "DDGIPass" }, 5, ERHIQueueType::Graphics);
    AddStage("GIDenoiser",             LOCTEXT("Stage_GIDenoiser", "GI 降噪阶段"),          true,  EPipelineDomain::Rasterization, "SVGFDenoiserPass",              { "SVGFDenoiserPass", "ReLAXDenoiserPass", "BilateralDenoiserPass" }, 6, ERHIQueueType::Graphics);
    AddStage("SpecularReflection",     LOCTEXT("Stage_SpecularRefl", "镜面反射阶段"),       true,  EPipelineDomain::Rasterization, "SpecularReflectionPass",        { "SpecularReflectionPass" }, 6, ERHIQueueType::Graphics);
    AddStage("LightingComposite",      LOCTEXT("Stage_Composite", "光照合成阶段"),          true,  EPipelineDomain::Rasterization, "LightingCompositePass",         { "LightingCompositePass" }, 7, ERHIQueueType::Graphics);
    AddStage("RayTracingCore",         LOCTEXT("Stage_RTCore", "光追核心阶段"),             false, EPipelineDomain::RayTracing,    "ReSTIRPTPass",                 { "ReSTIRPTPass", "UnbiasedPathTracerPass", "DirectRayTracingPass" }, 3, ERHIQueueType::Graphics);
    AddStage("RayTracingAccumulation", LOCTEXT("Stage_RTAccum", "光追累积阶段"),            true,  EPipelineDomain::RayTracing,    "ProgressiveAccumulationPass",  { "ProgressiveAccumulationPass" }, 4, ERHIQueueType::Graphics);
    AddStage("RayTracingDenoiser",     LOCTEXT("Stage_RTDenoiser", "光追降噪阶段"),         true,  EPipelineDomain::RayTracing,    "RayTracingSVGFDenoiserPass",   { "RayTracingSVGFDenoiserPass", "RayTracingReBLURDenoiserPass", "RayTracingDLRRDenoiserPass" }, 5, ERHIQueueType::Graphics);
    AddStage("SkyAndCloud",            LOCTEXT("Stage_SkyCloud", "大气与体积云阶段"),       true,  EPipelineDomain::Shared,        "SkyAndCloudPass",              { "SkyAndCloudPass" }, 8, ERHIQueueType::Graphics);
    AddStage("ParticleSimulation",     LOCTEXT("Stage_ParticleSim", "粒子仿真阶段"),        true,  EPipelineDomain::Shared,        "ParticleSimulationPass",       { "ParticleSimulationPass" }, 8, ERHIQueueType::AsyncCompute);
    AddStage("Translucency",           LOCTEXT("Stage_Translucency", "半透明阶段"),         true,  EPipelineDomain::Shared,        "TranslucencyPass",             { "TranslucencyPass" }, 9, ERHIQueueType::Graphics);
    AddStage("ParticleAndBillboard",   LOCTEXT("Stage_Particle", "粒子与公告牌绘制"),       true,  EPipelineDomain::Shared,        "ParticleAndBillboardPass",     { "ParticleAndBillboardPass" }, 10, ERHIQueueType::Graphics);
    AddStage("TemporalAA",             LOCTEXT("Stage_TemporalAA", "时域重建与超分阶段"),   true,  EPipelineDomain::Rasterization, DLSSPass.IsHardwareActive() ? "DLSSPass" : "TAAPass", { "DLSSPass", "TSRPass", "DLRRDenoiserPass", "TAAPass" }, 11, ERHIQueueType::Graphics);
    AddStage("AccumulationDoF",        LOCTEXT("Stage_DoF", "物理景深阶段"),                true,  EPipelineDomain::Shared,        "AccumulationDoFPass",          { "AccumulationDoFPass" }, 12, ERHIQueueType::Graphics);
    AddStage("EyeAdaptation",          LOCTEXT("Stage_EyeAdapt", "自动曝光阶段"),           true,  EPipelineDomain::Shared,        "AutoExposurePass",             { "AutoExposurePass" }, 13, ERHIQueueType::AsyncCompute);
    AddStage("SPDBloom",               LOCTEXT("Stage_SPDBloom", "SPD 泛光阶段"),           true,  EPipelineDomain::Shared,        "SPDBloomPass",                 { "SPDBloomPass" }, 13, ERHIQueueType::Graphics);
    AddStage("PostProcess",            LOCTEXT("Stage_PostProcess", "色调映射阶段"),        true,  EPipelineDomain::Shared,        "ToneMappingPass",              { "ToneMappingPass" }, 14, ERHIQueueType::Graphics);
}

void FRenderPipeline::RegisterBuiltinPasses()
{
    RegisterPassInstance("GPUSceneSyncPass", &GPUSceneSyncPass,
        { "GPUScene_DynamicSync" });
    RegisterPassInstance("SkeletalSkinningPass", &SkeletalSkinningPass,
        { "Skeletal_ComputeSkinning", "Skeletal_GBufferDraw", "Vegetation_GBufferDraw" });
    RegisterPassInstance("ForwardVisibilityPass", &ForwardVisPass,
        { "ForwardVisibilityPass" });
    RegisterPassInstance("GPUDrivenVisibilityPass", &GPUDrivenVisPass,
        { "GPUDriven_Phase1_CullAndRaster", "GPUDriven_Phase1_Cull", "GPUDriven_Phase1_Raster",
          "GPUDriven_BuildHiZ_Phase1", "GPUDriven_Phase2_Disocclusion", "GPUDriven_Phase2_Cull",
          "GPUDriven_Phase2_Raster", "GPUDriven_BuildHiZ_Final", "GPUDriven_RebuildHiZ_PostDynamic",
          "GPUDriven_VisibilityResolve" });
    RegisterPassInstance("DeferredDecalPass", &DeferredDecalPass,
        { "DeferredDecalPass" });
    RegisterPassInstance("CascadedShadowPass", &CascadedShadowPass,
        { "Shadow_ParallelCull",
          "Shadow_CSM_Clear",
          "Shadow_CSM_Cascade0", "Shadow_CSM_Cascade1", "Shadow_CSM_Cascade2", "Shadow_CSM_Cascade3",
          "Shadow_PointLight_0", "Shadow_PointLight_1", "Shadow_PointLight_2", "Shadow_PointLight_3",
          "Shadow_PointLight_4", "Shadow_PointLight_5", "Shadow_PointLight_6", "Shadow_PointLight_7" });
    RegisterPassInstance("StandardDeferredLightingPass", &StdDeferredPass,
        { "StandardDeferredLightingPass" });
    RegisterPassInstance("ClusteredDeferredLightingPass", &ClusteredDeferredPass,
        { "Clustered_BuildAABB", "Clustered_LightCull", "Clustered_DeferredLighting" });
    RegisterPassInstance("SSGIPass", &SSGIPass,
        { "SSGI_RayMarch" });
    RegisterPassInstance("DDGIPass", &DDGIPass,
        { "DDGI_RayTrace", "DDGI_UpdateIrradiance", "DDGI_UpdateVisibility", "DDGI_Evaluate" });
    RegisterPassInstance("HybridGIPass", &HybridGIPass,
        { "SSGI_RayMarch",
          "DDGI_RayTrace", "DDGI_UpdateIrradiance", "DDGI_UpdateVisibility", "DDGI_Evaluate" });
    RegisterPassInstance("ReSTIRGIPass", &ReSTIRGIPass,
        { "ReSTIRGI_SHARCAgeAndEvict", "ReSTIRGI_InitialSample", "ReSTIRGI_TemporalReuse",
          "ReSTIRGI_SpatialReuse_0", "ReSTIRGI_SpatialReuse_1", "ReSTIRGI_Resolve", "ReSTIRGI_BilateralUpsample", "ReSTIRGI_SHARCInject" });
    RegisterPassInstance("SVGFDenoiserPass", &SVGFDenoiserPass,
        { "SVGF_Temporal", "SVGF_Atrous_0", "SVGF_Atrous_1", "SVGF_Atrous_2", "SVGF_Atrous_3" });
    RegisterPassInstance("ReLAXDenoiserPass", &ReLAXDenoiserPass,
        { "ReLAX_Temporal", "ReLAX_Atrous_0", "ReLAX_Atrous_1", "ReLAX_Atrous_2" });
    RegisterPassInstance("BilateralDenoiserPass", &BilateralDenoiserPass,
        { "Bilateral_Pass0", "Bilateral_Pass1" });
    RegisterPassInstance("DLRRDenoiserPass", &DLRRPass,
        { "DLRR_GuidePack", "NVIDIA_DLRR_UnifiedEvaluate" });
    RegisterPassInstance("SpecularReflectionPass", &SpecularReflectionPass,
        { "IBL_IntegrateBRDFLUT", "IBL_GenerateSkyMip0", "IBL_PrefilterSkyGGX",
          "SpecularReflectionPass", "SpecularReSTIRSpatialPass", "SpecReflTemporalPass" });
    RegisterPassInstance("LightingCompositePass", &LightingCompositePass,
        { "LightingCompositePass" });
    RegisterPassInstance("SkyAndCloudPass", &SkyAndCloudPass,
        { "SkyAndCloudPass" });
    RegisterPassInstance("ParticleSimulationPass", &ParticleSimulationPass,
        { "Particle_Simulate" });
    RegisterPassInstance("TranslucencyPass", &TranslucencyPass,
        { "TranslucencyPass" });
    RegisterPassInstance("ParticleAndBillboardPass", &ParticleAndBillboardPass,
        { "Particle_RenderBillboards", "Billboard_Render" });
    RegisterPassInstance("DynamicWindPass", &DynamicWindPass,
        { "DynamicWind_IntegrateSprings" });
    RegisterPassInstance("VirtualShadowMapPass", &VirtualShadowMapPass,
        { "VSM_MarkAndAllocPages", "VSM_PhysicalPageIndirectRaster", "Shadow_ScreenSpaceContact" });
    RegisterPassInstance("MegaLightsPass", &MegaLightsPass,
        { "MegaLights_SampleAndTrace", "MegaLights_DenoiseAndResolve" });
    RegisterPassInstance("TSRPass", &TSRPass,
        { "TSR_DilateVelocityAndLinearAlphaGuide", "TSR_HistoryUpdateAndUpscale" });
    RegisterPassInstance("TAAPass", &TAAPass,
        { "TAA_Resolve", "TAA_RCAS" });
    RegisterPassInstance("DLSSPass", &DLSSPass,
        { "NVIDIA_DLSS_SR_Evaluate" });
    RegisterPassInstance("UnbiasedPathTracerPass", &UnbiasedPathTracerPass,
        { "PurePathTracingPass", "PurePathTracing_DepthBlit" });
    RegisterPassInstance("ReSTIRPTPass", &ReSTIRPTPass,
        { "ReSTIRPT_InitialTrace", "ReSTIRPT_TemporalReuse", "ReSTIRPT_SpatialReuse", "ReSTIRPT_Resolve", "ReSTIRPT_DepthBlit" });
    RegisterPassInstance("DirectRayTracingPass", &DirectRayTracingPass,
        { "PurePathTracingPass", "PurePathTracing_DepthBlit" });
    RegisterPassInstance("ProgressiveAccumulationPass", &ProgressiveAccumPass,
        { "PurePathTracing_Accumulate" });
    RegisterPassInstance("RayTracingSVGFDenoiserPass", &RayTracingSVGFDenoiserPass,
        { "RayTracingSVGF_Temporal",
          "RayTracingSVGF_Atrous_0", "RayTracingSVGF_Atrous_1", "RayTracingSVGF_Atrous_2",
          "RayTracingSVGF_Atrous_3", "RayTracingSVGF_Atrous_4" });
    RegisterPassInstance("RayTracingReBLURDenoiserPass", &RayTracingReBLURDenoiserPass,
        { "ReBLUR_PrePass", "ReBLUR_Temporal", "ReBLUR_HistoryFix", "ReBLUR_MainBlur", "ReBLUR_PostBlur" });
    RegisterPassInstance("RayTracingDLRRDenoiserPass", &RayTracingDLRRDenoiserPass,
        { "RT_DLRR_GuidePack", "NVIDIA_RT_DLRR_Evaluate" });
    RegisterPassInstance("AccumulationDoFPass", &AccumulationDoFPass,
        { "DoF_GatherBokeh" });
    RegisterPassInstance("AutoExposurePass", &AutoExposurePass,
        { "AutoExposure_ClearHistogram", "AutoExposure_BuildHistogram", "AutoExposure_Adapt", "AutoExposure_Readback" });
    RegisterPassInstance("SPDBloomPass", &SPDBloomPass,
        { "SPDBloom_Downsample4Mips", "SPDBloom_Upsample_2", "SPDBloom_Upsample_1", "SPDBloom_Upsample_0" });
    RegisterPassInstance("ToneMappingPass", &ToneMapPass,
        { "ToneMappingPass" });
}

void FRenderPipeline::RegisterBuiltinExecutors()
{
    RegisterStageExecutor("SkeletalSkinning", [this](FRenderStageBuildContext& Ctx)
    {
        if (Ctx.ImplTypeName == "SkeletalSkinningPass")
        {
            SkeletalSkinningPass.AddSkinningComputeToRDG(Ctx.Builder, Ctx.Scene, Ctx.View, Ctx.FrameIndex);
        }
    });

    struct FCompositeHistoryFrameState
    {
        FRDGTextureHandle PrevCompositeHDR;
        FRDGTextureHandle CurrCompositeHDR;
        bool bInitialized = false;
    };

    auto EnsureCompositeHistoryFrames = [](FRenderStageBuildContext& Ctx) -> FCompositeHistoryFrameState
    {
        if (const auto* Existing = Ctx.Blackboard.Find<FCompositeHistoryFrameState>(); Existing && Existing->bInitialized)
        {
            return *Existing;
        }
        const uint32 W = static_cast<uint32>(std::max(1, Ctx.View.ViewportSize.X));
        const uint32 H = static_cast<uint32>(std::max(1, Ctx.View.ViewportSize.Y));
        FCompositeHistoryFrameState State;
        Ctx.ViewportState.EnsureCompositeHistory(W, H);
        const uint32 PrevIdx = Ctx.ViewportState.CompositeHistoryIdx;
        const uint32 CurrIdx = 1u - Ctx.ViewportState.CompositeHistoryIdx;
        if (Ctx.ViewportState.bCompositeHistoryValid[PrevIdx] && PrevIdx != CurrIdx && Ctx.ViewportState.CompositeHistory[PrevIdx])
        {
            State.PrevCompositeHDR = Ctx.Builder.RegisterExternalTexture(
                "CompositeHDR_Prev", Ctx.ViewportState.CompositeHistory[PrevIdx], ERHIAccess::SRVCompute);
        }
        if (Ctx.ViewportState.CompositeHistory[CurrIdx])
        {
            State.CurrCompositeHDR = Ctx.Builder.RegisterExternalTexture(
                "CompositeHDR_Curr", Ctx.ViewportState.CompositeHistory[CurrIdx],
                Ctx.ViewportState.bCompositeHistoryValid[CurrIdx] ? ERHIAccess::SRVCompute : ERHIAccess::Unknown);
            Ctx.Builder.QueueTextureExtraction(State.CurrCompositeHDR, ERHIAccess::SRVCompute);
            Ctx.ViewportState.bCompositeHistoryValid[CurrIdx] = true;
            Ctx.ViewportState.CompositeHistoryIdx = CurrIdx;
        }
        State.bInitialized = true;
        Ctx.Blackboard.Set<FCompositeHistoryFrameState>(State);
        Ctx.Blackboard.SetTexture("PrevCompositeHDR", State.PrevCompositeHDR);
        Ctx.Blackboard.SetTexture("CurrCompositeHDR", State.CurrCompositeHDR);
        return State;
    };

    RegisterStageExecutor("DynamicWind", [this](FRenderStageBuildContext& Ctx)
    {
        if (Ctx.ImplTypeName == "DynamicWindPass")
        {
            const float Dt = std::max(0.0f, Ctx.View.TimeSeconds - Ctx.View.PrevTimeSeconds);
            const FRDGBufferHandle WindBuf = DynamicWindPass.AddToRDG(Ctx.Builder, Ctx.Scene, Ctx.View.TimeSeconds, Dt, Ctx.FrameIndex, ERHIQueueType::AsyncCompute);
            if (WindBuf.IsValid())
            {
                Ctx.Blackboard.SetBuffer("WindSpringBuffer", WindBuf);
            }
        }
    });

    RegisterStageExecutor("GPUSceneUpdate", [this](FRenderStageBuildContext& Ctx)
    {
        if (Ctx.ImplTypeName == "GPUSceneSyncPass" && GDynamicRHI)
        {
            GPUSceneSyncPass.AddToRDG(Ctx.Builder, *GDynamicRHI, Ctx.GPUScene, Ctx.Scene, SkeletalSkinningPass.GetRTInputs(), Ctx.FrameIndex);
        }
    });

    RegisterStageExecutor("Visibility", [this](FRenderStageBuildContext& Ctx)
    {
        FRDGTextureHandle HiZHandle;
        FVisibilityDebugOutputs VisDebug;
        const bool bUseGPUDriven = (Ctx.ImplTypeName != "ForwardVisibilityPass") && Ctx.GPUScene.IsValid();
        FGBufferTargets GBuffer = bUseGPUDriven
            ? GPUDrivenVisPass.AddToRDG(Ctx.Builder, Ctx.GPUScene, Ctx.View, &HiZHandle, Ctx.FrameIndex, &Ctx.Scene,
                (Ctx.GetStageImpl("Shadow", "CascadedShadowPass") == "VirtualShadowMapPass") ? &VirtualShadowMapPass : nullptr,
                &VisDebug)
            : ForwardVisPass.AddToRDG(Ctx.Builder, Ctx.Scene, Ctx.View, Ctx.FrameIndex);

        const bool bDrewSkeletal = (Ctx.GetStageImpl("SkeletalSkinning", "SkeletalSkinningPass") == "SkeletalSkinningPass") &&
                                   !Ctx.Scene.SkeletalMeshes.empty();
        if (bDrewSkeletal)
        {
            SkeletalSkinningPass.AddGBufferDrawToRDG(Ctx.Builder, GBuffer, Ctx.Scene, Ctx.View, Ctx.FrameIndex);
        }
        const FRDGBufferHandle WindSpringBuf = Ctx.Blackboard.GetBuffer("WindSpringBuffer");
        VegetationPass.AddToRDG(Ctx.Builder, GBuffer, Ctx.Scene, Ctx.View, Ctx.FrameIndex, WindSpringBuf);

        if (bUseGPUDriven && HiZHandle.IsValid() && (bDrewSkeletal || !Ctx.Scene.VegetationClusters.empty()))
        {
            GPUDrivenVisPass.RebuildHiZAfterDynamicDepth(Ctx.Builder, GBuffer.SceneDepth, HiZHandle, Ctx.View.ViewportSize);
        }

        Ctx.Blackboard.Set<FGBufferTargets>(GBuffer);
        Ctx.SetOutputTexture("GBuffer_AlbedoMetallic", GBuffer.GBufferA);
        Ctx.SetOutputTexture("GBuffer_NormalRoughness", GBuffer.GBufferB);
        Ctx.SetOutputTexture("GBuffer_EmissiveAO", GBuffer.GBufferC);
        Ctx.SetOutputTexture("SceneDepth", GBuffer.SceneDepth);
        Ctx.SetOutputTexture("MotionVector", GBuffer.MotionVector);
        Ctx.SetOutputTexture("HiZPyramid", HiZHandle);

        Ctx.Blackboard.PublishPin("GBuffer_AlbedoMetallic", GBuffer.GBufferA, static_cast<uint32>(EPinInspectMode::Albedo));
        Ctx.Blackboard.PublishPin("Albedo", GBuffer.GBufferA, static_cast<uint32>(EPinInspectMode::Albedo));
        Ctx.Blackboard.PublishPin("Metallic", GBuffer.GBufferA, static_cast<uint32>(EPinInspectMode::Metallic));
        Ctx.Blackboard.PublishPin("GBuffer_NormalRoughness", GBuffer.GBufferB, static_cast<uint32>(EPinInspectMode::WorldNormal));
        Ctx.Blackboard.PublishPin("WorldNormal", GBuffer.GBufferB, static_cast<uint32>(EPinInspectMode::WorldNormal));
        Ctx.Blackboard.PublishPin("Roughness", GBuffer.GBufferB, static_cast<uint32>(EPinInspectMode::Roughness));
        Ctx.Blackboard.PublishPin("GBuffer_EmissiveAO", GBuffer.GBufferC, static_cast<uint32>(EPinInspectMode::HDRACES));
        Ctx.Blackboard.PublishPin("Emissive", GBuffer.GBufferC, static_cast<uint32>(EPinInspectMode::HDRACES));
        Ctx.Blackboard.PublishPin("AmbientOcclusion", GBuffer.GBufferC, static_cast<uint32>(EPinInspectMode::AmbientOcclusion));
        Ctx.Blackboard.PublishPin("SceneDepth", GBuffer.SceneDepth, static_cast<uint32>(EPinInspectMode::SceneDepth));
        Ctx.Blackboard.PublishPin("MotionVector", GBuffer.MotionVector, static_cast<uint32>(EPinInspectMode::MotionVector));
        if (HiZHandle.IsValid())
        {
            Ctx.Blackboard.PublishPin("HiZPyramid", HiZHandle, static_cast<uint32>(EPinInspectMode::HiZPyramid));
        }
        if (VisDebug.VisibilityBuffer.IsValid())
        {
            Ctx.Blackboard.PublishPin("VisibilityBuffer", VisDebug.VisibilityBuffer, static_cast<uint32>(EPinInspectMode::UintHash));
        }
        if (VisDebug.ClusterID.IsValid())
        {
            Ctx.Blackboard.PublishPin("ClusterID", VisDebug.ClusterID, static_cast<uint32>(EPinInspectMode::UintClusterID));
        }
        if (VisDebug.MaterialDepth.IsValid())
        {
            Ctx.Blackboard.PublishPin("MaterialDepth", VisDebug.MaterialDepth, static_cast<uint32>(EPinInspectMode::UintMaterialDepth));
        }
    });

    RegisterStageExecutor("DeferredDecal", [this](FRenderStageBuildContext& Ctx)
    {
        if (FGBufferTargets* GBuffer = Ctx.Blackboard.Find<FGBufferTargets>())
        {
            // In RayTracing mode there is no GBuffer; decals are evaluated directly inside PathTracing.usf
            if (Ctx.ImplTypeName == "DeferredDecalPass" && GBuffer->GBufferA.IsValid())
            {
                DeferredDecalPass.AddToRDG(Ctx.Builder, *GBuffer, Ctx.Scene, Ctx.View, Ctx.FrameIndex);
            }
            Ctx.SetOutputTexture("GBuffer_AlbedoMetallic", GBuffer->GBufferA);
            Ctx.SetOutputTexture("GBuffer_NormalRoughness", GBuffer->GBufferB);
        }
    });

    RegisterStageExecutor("Shadow", [this](FRenderStageBuildContext& Ctx)
    {
        if (Ctx.ImplTypeName == "CascadedShadowPass" || Ctx.ImplTypeName == "VirtualShadowMapPass")
        {
            const bool bUseVSM = (Ctx.ImplTypeName == "VirtualShadowMapPass");
            FRDGTextureHandle ContactMask;
            if (bUseVSM)
            {
                if (const FGBufferTargets* GBuffer = Ctx.Blackboard.Find<FGBufferTargets>())
                {
                    ContactMask = VirtualShadowMapPass.AddContactAndPageManagementToRDG(
                        Ctx.Builder, *GBuffer, Ctx.Scene, Ctx.View, Ctx.FrameIndex);
                    VirtualShadowMapPass.AddPhysicalPageRasterToRDG(
                        Ctx.Builder,
                        Ctx.GPUScene,
                        GPUDrivenVisPass.GetVSMShadowClusterBuffer(),
                        GPUDrivenVisPass.GetVSMShadowClusterCountBuffer(),
                        GPUDrivenVisPass.GetFrameVSMShadowClusterRDG(),
                        GPUDrivenVisPass.GetFrameVSMShadowClusterCountRDG(),
                        Ctx.Scene,
                        Ctx.View,
                        Ctx.FrameIndex);
                    Ctx.SetOutputTexture("ContactShadowMask", ContactMask);
                }
            }
            FCascadedShadowData ShadowData = CascadedShadowPass.AddToRDG(
                Ctx.Builder, Ctx.Scene, Ctx.View, Ctx.FrameIndex,
                &SkeletalSkinningPass.GetShadowDrawItems(), &Ctx.GPUScene,
                bUseVSM ? &VirtualShadowMapPass : nullptr);
            const FRDGTextureHandle ShadowAtlas = ShadowData.ShadowAtlas;
            Ctx.Blackboard.Set<FCascadedShadowData>(std::move(ShadowData));
            if (ShadowAtlas.IsValid())
            {
                Ctx.SetOutputTexture("ShadowAtlas", ShadowAtlas);
                Ctx.Blackboard.PublishPin("ShadowAtlas", ShadowAtlas, static_cast<uint32>(EPinInspectMode::ShadowAtlas));
            }
        }
    });

    RegisterStageExecutor("DeferredLighting", [this](FRenderStageBuildContext& Ctx)
    {
        auto& GIModeState = Ctx.Blackboard.GetOrCreate<FGIFrameModeState>();
        const FString CompImpl = Ctx.GetStageImpl("LightingComposite", "LightingCompositePass");
        const FString GIImpl = Ctx.GetStageImpl("GlobalIllumination", "ReSTIRGIPass");
        GIModeState.bUseComposite = (CompImpl == "LightingCompositePass");
        if (GIImpl == "SSGIPass")          GIModeState.GIMode = EGIBlendMode::SSGI;
        else if (GIImpl == "DDGIPass")     GIModeState.GIMode = EGIBlendMode::DDGI;
        else if (GIImpl == "HybridGIPass") GIModeState.GIMode = EGIBlendMode::Hybrid;
        else if (GIImpl == "ReSTIRGIPass") GIModeState.GIMode = EGIBlendMode::ReSTIRGI;
        else                               GIModeState.GIMode = EGIBlendMode::Off;

        GIModeState.bUseSSGI = (GIModeState.GIMode == EGIBlendMode::SSGI || GIModeState.GIMode == EGIBlendMode::Hybrid);
        GIModeState.bUseDDGI = (GIModeState.GIMode == EGIBlendMode::DDGI || GIModeState.GIMode == EGIBlendMode::Hybrid);
        GIModeState.bUseReSTIR = (GIModeState.GIMode == EGIBlendMode::ReSTIRGI);
        const bool bSuppressDiffuseIBL = GIModeState.bUseComposite && (GIModeState.GIMode != EGIBlendMode::Off);
        const bool bUseClustered = (Ctx.ImplTypeName != "StandardDeferredLightingPass");
        const FCascadedShadowData* ShadowPtr = Ctx.Blackboard.Find<FCascadedShadowData>();
        FGBufferTargets GBuffer = Ctx.Blackboard.GetOrCreate<FGBufferTargets>();

        FRDGTextureHandle DirectHDR = (Ctx.ImplTypeName == "MegaLightsPass")
            ? MegaLightsPass.AddToRDG(Ctx.Builder, GBuffer, Ctx.Scene, Ctx.View, Ctx.FrameIndex, ShadowPtr, &Ctx.GPUScene, bSuppressDiffuseIBL)
            : (bUseClustered
                ? ClusteredDeferredPass.AddToRDG(Ctx.Builder, GBuffer, Ctx.Scene, Ctx.View, ShadowPtr, bSuppressDiffuseIBL, Ctx.FrameIndex)
                : StdDeferredPass.AddToRDG(Ctx.Builder, GBuffer, Ctx.Scene, Ctx.View, ShadowPtr, bSuppressDiffuseIBL));

        Ctx.SetOutputTexture("SceneColorHDR", DirectHDR);
        Ctx.Blackboard.SetTexture("FinalHDR", DirectHDR);
        Ctx.Blackboard.PublishPin("SceneColorHDR", DirectHDR, static_cast<uint32>(EPinInspectMode::HDRACES));
    });

    RegisterStageExecutor("GlobalIllumination", [this, EnsureCompositeHistoryFrames](FRenderStageBuildContext& Ctx)
    {
        const auto& GIModeState = Ctx.Blackboard.GetOrCreate<FGIFrameModeState>();
        const FCascadedShadowData* ShadowPtr = Ctx.Blackboard.Find<FCascadedShadowData>();
        const FGBufferTargets& GBuffer = Ctx.Blackboard.GetOrCreate<FGBufferTargets>();
        const FRDGTextureHandle HiZHandle = Ctx.GetInputTexture("HiZPyramid", "HiZPyramid");
        const FRDGTextureHandle DirectHDR = Ctx.GetInputTexture("DirectHDR", "SceneColorHDR");

        FRDGTextureHandle PrevCompositeHDR;
        if (GIModeState.bUseComposite)
        {
            const auto Hist = EnsureCompositeHistoryFrames(Ctx);
            if (GIModeState.bUseSSGI || GIModeState.bUseReSTIR)
            {
                PrevCompositeHDR = Hist.PrevCompositeHDR;
            }
        }

        SSGIPass.MaxBounces = GIMaxBounces;
        ReSTIRGIPass.MaxBounces = GIMaxBounces;
        DDGIPass.MaxBounces = GIMaxBounces;

        FRDGTextureHandle RawGIHandle;
        if (GIModeState.bUseSSGI)
        {
            FRDGTextureHandle SSGIFeedback = (GIMaxBounces <= 1u) ? DirectHDR : PrevCompositeHDR;
            RawGIHandle = SSGIPass.AddToRDG(Ctx.Builder, GBuffer, HiZHandle, SSGIFeedback, Ctx.View, Ctx.FrameIndex);
        }
        else if (GIModeState.bUseReSTIR)
        {
            const bool bUseUnifiedDLRR = (Ctx.GetStageImpl("TemporalAA", "DLSSPass") == "DLRRDenoiserPass") &&
                                         DLRRPass.IsHardwareActive();
            const bool bSVGFActive = !bUseUnifiedDLRR && (Ctx.GetStageImpl("GIDenoiser", "SVGFDenoiserPass") == "SVGFDenoiserPass");
            FRHITextureRef PrevSVGFMom = bSVGFActive ? SVGFDenoiserPass.GetLatestMomentsTexture() : nullptr;
            FRDGBufferHandle SHARCTableH;
            FRDGBufferHandle SHARCSH1PayH;
            RawGIHandle = ReSTIRGIPass.AddToRDG(Ctx.Builder, GBuffer, HiZHandle, PrevCompositeHDR, Ctx.View, Ctx.FrameIndex, &Ctx.Scene, ShadowPtr, &Ctx.GPUScene, bUseUnifiedDLRR, PrevSVGFMom, &SHARCTableH, &SHARCSH1PayH);
            if (SHARCTableH.IsValid())  Ctx.Blackboard.SetBuffer("SHARCTable", SHARCTableH);
            if (SHARCSH1PayH.IsValid()) Ctx.Blackboard.SetBuffer("SHARCSH1Payload", SHARCSH1PayH);
        }
        Ctx.SetOutputTexture("RawGI", RawGIHandle);

        if (GIModeState.bUseDDGI)
        {
            FRDGTextureHandle DDGIAtlasHandle;
            FRDGTextureHandle DDGIHandle = DDGIPass.AddToRDG(Ctx.Builder, GBuffer, Ctx.Scene, Ctx.View, ShadowPtr, Ctx.Scene.SceneBounds, &DDGIAtlasHandle, Ctx.FrameIndex, &Ctx.GPUScene);
            Ctx.SetOutputTexture("DDGIIrradiance", DDGIHandle);
            Ctx.Blackboard.PublishPin("DDGIIrradiance", DDGIHandle, static_cast<uint32>(EPinInspectMode::HDRACES));
            if (DDGIAtlasHandle.IsValid())
            {
                Ctx.SetOutputTexture("DDGIAtlas", DDGIAtlasHandle);
                Ctx.Blackboard.PublishPin("DDGIAtlas", DDGIAtlasHandle, static_cast<uint32>(EPinInspectMode::HDRACES));
            }
        }
    });

    RegisterStageExecutor("GIDenoiser", [this](FRenderStageBuildContext& Ctx)
    {
        const FGBufferTargets& GBuffer = Ctx.Blackboard.GetOrCreate<FGBufferTargets>();
        FRDGTextureHandle SSGIHandle = Ctx.GetInputTexture("RawGI", "RawGI");
        const FString TAAImpl = Ctx.GetStageImpl("TemporalAA", "DLSSPass");
        const bool bUnifiedDLRR = (TAAImpl == "DLRRDenoiserPass") && DLRRPass.IsHardwareActive();
        const bool bUsingReSTIR = (Ctx.GetStageImpl("GlobalIllumination", "") == "ReSTIRGIPass");
        if (SSGIHandle.IsValid())
        {
            if (bUnifiedDLRR)
            {
                // Unified DLSS-RR at TemporalAA consumes combined linear HDR directly so albedo KD
                // is modulated ONCE in LightingComposite; pass RawGI straight through with zero cost.
            }
            else if (Ctx.ImplTypeName == "SVGFDenoiserPass")
            {
                SSGIHandle = SVGFDenoiserPass.AddToRDG(Ctx.Builder, GBuffer, SSGIHandle, Ctx.View, Ctx.FrameIndex, bUsingReSTIR);
            }
            else if (Ctx.ImplTypeName == "ReLAXDenoiserPass")
            {
                SSGIHandle = ReLAXDenoiserPass.AddToRDG(Ctx.Builder, GBuffer, SSGIHandle, Ctx.View, Ctx.FrameIndex, bUsingReSTIR);
            }
            else if (Ctx.ImplTypeName == "BilateralDenoiserPass")
            {
                SSGIHandle = BilateralDenoiserPass.AddToRDG(Ctx.Builder, GBuffer, SSGIHandle, Ctx.View, Ctx.FrameIndex, bUsingReSTIR);
            }
            else if (Ctx.ImplTypeName == "NullRenderPass" && TAAImpl == "DLRRDenoiserPass" && !DLRRPass.IsHardwareActive())
            {
                // Non-RTX fallback when unified DLRR was requested but hardware is unavailable
                SSGIHandle = SVGFDenoiserPass.AddToRDG(Ctx.Builder, GBuffer, SSGIHandle, Ctx.View, Ctx.FrameIndex, bUsingReSTIR);
            }
            Ctx.SetOutputTexture("SSGIIrradiance", SSGIHandle);
            Ctx.Blackboard.PublishPin("SSGIIrradiance", SSGIHandle, static_cast<uint32>(EPinInspectMode::HDRACES));
        }

        const FRDGTextureHandle DDGIHandle = Ctx.Blackboard.GetTexture("DDGIIrradiance");
        const FRDGTextureHandle CombinedGI = SSGIHandle.IsValid() ? SSGIHandle : DDGIHandle;
        if (CombinedGI.IsValid())
        {
            Ctx.Blackboard.PublishPin("GIIrradiance", CombinedGI, static_cast<uint32>(EPinInspectMode::HDRACES));
        }
    });

    RegisterStageExecutor("SpecularReflection", [this, EnsureCompositeHistoryFrames](FRenderStageBuildContext& Ctx)
    {
        if (Ctx.ImplTypeName != "SpecularReflectionPass")
        {
            return;
        }
        const auto& GIModeState = Ctx.Blackboard.GetOrCreate<FGIFrameModeState>();
        const FGBufferTargets& GBuffer = Ctx.Blackboard.GetOrCreate<FGBufferTargets>();
        const auto Hist = EnsureCompositeHistoryFrames(Ctx);
        const float SkyIBLScale = (Ctx.Scene.DirectionalLight.Intensity > 1e-4f)
            ? std::min(Ctx.Scene.DirectionalLight.Intensity / 2.0f, 1.0f)
            : 0.0f;
        const bool bUnifiedDLRR = (Ctx.GetStageImpl("TemporalAA", "DLSSPass") == "DLRRDenoiserPass") &&
                                  DLRRPass.IsHardwareActive();
        FRHIBufferRef SharedSHARCUBuf = GIModeState.bUseReSTIR ? ReSTIRGIPass.GetActiveSHARCUniformBuffer(Ctx.FrameIndex) : nullptr;
        FRHIBufferRef SharedSHARCTbl  = GIModeState.bUseReSTIR ? ReSTIRGIPass.GetSHARCTableBuffer() : nullptr;
        FRDGBufferHandle SharedSHARCTblH = GIModeState.bUseReSTIR ? Ctx.Blackboard.GetBuffer("SHARCTable") : FRDGBufferHandle{};
        FRDGBufferHandle SharedSHARCSH1H = GIModeState.bUseReSTIR ? Ctx.Blackboard.GetBuffer("SHARCSH1Payload") : FRDGBufferHandle{};

        const FSpecularReflectionOutput SpecOut = SpecularReflectionPass.AddToRDG(
            Ctx.Builder, GBuffer, Hist.PrevCompositeHDR, Ctx.View, SkyIBLScale,
            &Ctx.Scene, &Ctx.GPUScene, Ctx.FrameIndex, !bUnifiedDLRR, SharedSHARCUBuf, SharedSHARCTbl,
            SharedSHARCTblH, SharedSHARCSH1H);
        if (SpecOut.SpecularHDR.IsValid())
        {
            Ctx.SetOutputTexture("SpecularReflectionHDR", SpecOut.SpecularHDR);
            Ctx.Blackboard.PublishPin("SpecularReflectionHDR", SpecOut.SpecularHDR, static_cast<uint32>(EPinInspectMode::HDRACES));
        }
        if (SpecOut.BRDFLUT.IsValid())
        {
            Ctx.SetOutputTexture("IBL_BRDFLUT", SpecOut.BRDFLUT);
        }
    });

    RegisterStageExecutor("LightingComposite", [this, EnsureCompositeHistoryFrames](FRenderStageBuildContext& Ctx)
    {
        const auto& GIModeState = Ctx.Blackboard.GetOrCreate<FGIFrameModeState>();
        const FGBufferTargets& GBuffer = Ctx.Blackboard.GetOrCreate<FGBufferTargets>();
        const FRDGTextureHandle DirectHDR = Ctx.GetInputTexture("DirectHDR", "SceneColorHDR");
        const FRDGTextureHandle SSGIHandle = Ctx.GetInputTexture("SSGIIrradiance", "SSGIIrradiance");
        const FRDGTextureHandle DDGIHandle = Ctx.GetInputTexture("DDGIIrradiance", "DDGIIrradiance");
        const FRDGTextureHandle SpecReflHDR = Ctx.GetInputTexture("SpecularReflectionHDR", "SpecularReflectionHDR");
        const FRDGTextureHandle BRDFLUT = Ctx.Blackboard.GetTexture("IBL_BRDFLUT");
        FRDGTextureHandle FinalHDR = DirectHDR;

        if (GIModeState.bUseComposite)
        {
            const auto Hist = EnsureCompositeHistoryFrames(Ctx);
            if (Hist.CurrCompositeHDR.IsValid())
            {
                const float SkyIBLScale = (Ctx.Scene.DirectionalLight.Intensity > 1e-4f)
                    ? std::min(Ctx.Scene.DirectionalLight.Intensity / 2.0f, 1.0f)
                    : 0.0f;
                LightingCompositePass.AddToRDG(
                    Ctx.Builder, GBuffer, DirectHDR, SSGIHandle, DDGIHandle, Hist.CurrCompositeHDR,
                    Ctx.View, GIModeState.GIMode, GIIntensity, SkyIBLScale,
                    SpecReflHDR, BRDFLUT, &Ctx.Scene, &Ctx.GPUScene, Ctx.FrameIndex);
                FinalHDR = Hist.CurrCompositeHDR;
            }
        }
        Ctx.SetOutputTexture("CompositeHDR", FinalHDR);
        Ctx.Blackboard.SetTexture("FinalHDR", FinalHDR);
        Ctx.Blackboard.PublishPin("CompositeHDR", FinalHDR, static_cast<uint32>(EPinInspectMode::HDRACES));
    });

    RegisterStageExecutor("SkyAndCloud", [this](FRenderStageBuildContext& Ctx)
    {
        const FGBufferTargets& GBuffer = Ctx.Blackboard.GetOrCreate<FGBufferTargets>();
        FRDGTextureHandle FinalHDR = Ctx.GetInputTexture("SceneHDR", "FinalHDR");
        if (Ctx.ImplTypeName == "SkyAndCloudPass")
        {
            FRDGTextureHandle SkyCloudHDR = SkyAndCloudPass.AddToRDG(Ctx.Builder, FinalHDR, GBuffer.SceneDepth, Ctx.Scene, Ctx.View, Ctx.FrameIndex);
            FinalHDR = SkyCloudHDR;
            Ctx.Blackboard.SetTexture("FinalHDR", FinalHDR);
            Ctx.Blackboard.PublishPin("SkyAndCloudHDR", SkyCloudHDR, static_cast<uint32>(EPinInspectMode::HDRACES));
        }
        Ctx.SetOutputTexture("SkyAndCloudHDR", FinalHDR);
    });

    RegisterStageExecutor("ParticleSimulation", [this](FRenderStageBuildContext& Ctx)
    {
        if (Ctx.ImplTypeName == "ParticleSimulationPass")
        {
            FParticleSimFrameData SimData = ParticleAndBillboardPass.AddSimulationToRDG(
                Ctx.Builder, Ctx.Scene, Ctx.View, Ctx.FrameIndex, ERHIQueueType::AsyncCompute);
            if (SimData.bValid)
            {
                Ctx.Blackboard.SetBuffer("ParticleBuffer", SimData.ParticleBufH);
                Ctx.Blackboard.Set<FParticleSimFrameData>(std::move(SimData));
            }
        }
    });

    RegisterStageExecutor("Translucency", [this](FRenderStageBuildContext& Ctx)
    {
        const FGBufferTargets& GBuffer = Ctx.Blackboard.GetOrCreate<FGBufferTargets>();
        const FRDGTextureHandle FinalHDR = Ctx.GetInputTexture("SceneHDR", "FinalHDR");
        if (Ctx.ImplTypeName == "TranslucencyPass")
        {
            TranslucencyPass.AddToRDG(Ctx.Builder, FinalHDR, GBuffer.SceneDepth, Ctx.Scene, Ctx.View, Ctx.FrameIndex);
        }
        Ctx.SetOutputTexture("TranslucentHDR", FinalHDR);
        Ctx.Blackboard.SetTexture("FinalHDR", FinalHDR);
        Ctx.Blackboard.PublishPin("TranslucentHDR", FinalHDR, static_cast<uint32>(EPinInspectMode::HDRACES));
    });

    RegisterStageExecutor("ParticleAndBillboard", [this](FRenderStageBuildContext& Ctx)
    {
        const FGBufferTargets& GBuffer = Ctx.Blackboard.GetOrCreate<FGBufferTargets>();
        const FRDGTextureHandle FinalHDR = Ctx.GetInputTexture("SceneHDR", "FinalHDR");
        if (Ctx.ImplTypeName == "ParticleAndBillboardPass")
        {
            const FParticleSimFrameData* SimData = Ctx.Blackboard.Find<FParticleSimFrameData>();
            ParticleAndBillboardPass.AddRenderToRDG(Ctx.Builder, FinalHDR, GBuffer.SceneDepth, Ctx.Scene, Ctx.View, Ctx.FrameIndex, SimData);
        }
        Ctx.SetOutputTexture("ParticleHDR", FinalHDR);
        Ctx.Blackboard.SetTexture("FinalHDR", FinalHDR);
        Ctx.Blackboard.PublishPin("ParticleHDR", FinalHDR, static_cast<uint32>(EPinInspectMode::HDRACES));
    });

    RegisterStageExecutor("TemporalAA", [this](FRenderStageBuildContext& Ctx)
    {
        const FGBufferTargets& GBuffer = Ctx.Blackboard.GetOrCreate<FGBufferTargets>();
        FRDGTextureHandle FinalHDR = Ctx.GetInputTexture("SceneHDR", "FinalHDR");
        const FIntPoint* DisplaySizePtr = Ctx.Blackboard.Find<FIntPoint>();
        const FIntPoint DisplaySize = DisplaySizePtr ? *DisplaySizePtr : Ctx.View.ViewportSize;

        if (Ctx.ImplTypeName == "TSRPass")
        {
            FinalHDR = TSRPass.AddToRDG(Ctx.Builder, FinalHDR, GBuffer.SceneDepth, GBuffer.MotionVector, Ctx.View, DisplaySize, {}, Ctx.FrameIndex);
        }
        else if (Ctx.ImplTypeName == "DLRRDenoiserPass")
        {
            if (DLRRPass.IsHardwareActive())
            {
                // Single unified NGX DLUnified pass: denoises combined linear HDR + upscales RenderSize -> DisplaySize
                FRDGTextureHandle UnifiedHDR = DLRRPass.AddUnifiedToRDG(Ctx.Builder, FinalHDR, GBuffer, Ctx.View, DisplaySize);
                if (!UnifiedHDR.IsValid())
                {
                    UnifiedHDR = TAAPass.AddToRDG(Ctx.Builder, FinalHDR, GBuffer, Ctx.View, Ctx.FrameIndex, &DisplaySize);
                }
                FinalHDR = UnifiedHDR;
            }
            else
            {
                FRDGTextureHandle FallbackHDR = DLSSPass.IsHardwareActive()
                    ? DLSSPass.AddToRDG(Ctx.Builder, FinalHDR, GBuffer, Ctx.View, DisplaySize)
                    : FRDGTextureHandle{};
                if (!FallbackHDR.IsValid())
                {
                    FallbackHDR = TAAPass.AddToRDG(Ctx.Builder, FinalHDR, GBuffer, Ctx.View, Ctx.FrameIndex, &DisplaySize);
                }
                FinalHDR = FallbackHDR;
            }
        }
        else if (Ctx.ImplTypeName == "DLSSPass")
        {
            FRDGTextureHandle DLSSHDR = DLSSPass.AddToRDG(Ctx.Builder, FinalHDR, GBuffer, Ctx.View, DisplaySize);
            if (!DLSSHDR.IsValid())
            {
                // Automatic fallback to TAAPass (with spatial upscale to DisplaySize if dual-res was active)
                DLSSHDR = TAAPass.AddToRDG(Ctx.Builder, FinalHDR, GBuffer, Ctx.View, Ctx.FrameIndex, &DisplaySize);
            }
            FinalHDR = DLSSHDR;
        }
        else if (Ctx.ImplTypeName == "TAAPass")
        {
            FRDGTextureHandle TAAHDR = TAAPass.AddToRDG(Ctx.Builder, FinalHDR, GBuffer, Ctx.View, Ctx.FrameIndex, &DisplaySize);
            FinalHDR = TAAHDR;
        }
        Ctx.SetOutputTexture("TemporalAAHDR", FinalHDR);
        Ctx.Blackboard.SetTexture("FinalHDR", FinalHDR);
        Ctx.Blackboard.PublishPin("TemporalAAHDR", FinalHDR, static_cast<uint32>(EPinInspectMode::HDRACES));
    });

    RegisterStageExecutor("AccumulationDoF", [this](FRenderStageBuildContext& Ctx)
    {
        const FGBufferTargets& GBuffer = Ctx.Blackboard.GetOrCreate<FGBufferTargets>();
        FRDGTextureHandle FinalHDR = Ctx.GetInputTexture("SceneHDR", "FinalHDR");
        if (Ctx.ImplTypeName == "AccumulationDoFPass" && FinalHDR.IsValid() && GBuffer.SceneDepth.IsValid())
        {
            FinalHDR = AccumulationDoFPass.AddToRDG(Ctx.Builder, FinalHDR, GBuffer.SceneDepth, Ctx.View);
        }
        Ctx.SetOutputTexture("DoFHDR", FinalHDR);
        Ctx.Blackboard.SetTexture("FinalHDR", FinalHDR);
        if (FinalHDR.IsValid())
        {
            Ctx.Blackboard.PublishPin("DoFHDR", FinalHDR, static_cast<uint32>(EPinInspectMode::HDRACES));
        }
    });

    RegisterStageExecutor("EyeAdaptation", [this](FRenderStageBuildContext& Ctx)
    {
        const FRDGTextureHandle InputHDR = Ctx.GetInputTexture("SceneHDR", "FinalHDR");
        if (Ctx.ImplTypeName == "AutoExposurePass" && InputHDR.IsValid())
        {
            const FRDGBufferHandle ExpBuf = AutoExposurePass.AddToRDG(
                Ctx.Builder, InputHDR, Ctx.View, Ctx.FrameIndex, ERHIQueueType::AsyncCompute);
            if (ExpBuf.IsValid())
            {
                Ctx.Blackboard.SetBuffer("ExposureStateBuffer", ExpBuf);
            }
        }
    });

    RegisterStageExecutor("SPDBloom", [this](FRenderStageBuildContext& Ctx)
    {
        const FRDGTextureHandle InputHDR = Ctx.GetInputTexture("SceneHDR", "FinalHDR");
        if (Ctx.ImplTypeName == "SPDBloomPass" && InputHDR.IsValid())
        {
            const FRDGBufferHandle ExpBuf = Ctx.Blackboard.GetBuffer("ExposureStateBuffer");
            const FRDGTextureHandle BloomHDR = SPDBloomPass.AddToRDG(Ctx.Builder, InputHDR, Ctx.View, ExpBuf, ToneMapPass.Exposure);
            if (BloomHDR.IsValid())
            {
                Ctx.SetOutputTexture("BloomHDR", BloomHDR);
                Ctx.Blackboard.PublishPin("BloomHDR", BloomHDR, static_cast<uint32>(EPinInspectMode::HDRACES));
            }
        }
    });

    RegisterStageExecutor("RayTracingCore", [this](FRenderStageBuildContext& Ctx)
    {
        auto& GBuffer = Ctx.Blackboard.GetOrCreate<FGBufferTargets>();
        FPathTracingGuides Guides;
        const bool bEnableDecals = (Ctx.GetStageImpl("DeferredDecal", "DeferredDecalPass") == "DeferredDecalPass");
        FRDGTextureHandle PathTracingHDR;
        if (Ctx.ImplTypeName == "ReSTIRPTPass")
        {
            PathTracingHDR = ReSTIRPTPass.AddToRDG(
                Ctx.Builder, Ctx.Scene, Ctx.GPUScene, Ctx.View, Ctx.FrameIndex,
                &GBuffer.SceneDepth, bEnableDecals, &Guides);
        }
        else
        {
            const bool bDirectOnly = (Ctx.ImplTypeName == "DirectRayTracingPass");
            PathTracingHDR = UnbiasedPathTracerPass.AddToRDG(
                Ctx.Builder, Ctx.Scene, Ctx.GPUScene, Ctx.View, Ctx.FrameIndex,
                bDirectOnly, &GBuffer.SceneDepth, bEnableDecals, &Guides);
        }
        Ctx.Blackboard.Set<FPathTracingGuides>(Guides);
        Ctx.SetOutputTexture("PathTracingHDR", PathTracingHDR);
        Ctx.Blackboard.SetTexture("FinalHDR", PathTracingHDR);
        Ctx.Blackboard.PublishPin("PathTracingHDR", PathTracingHDR, static_cast<uint32>(EPinInspectMode::HDRACES));
        if (Guides.AlbedoRoughness.IsValid())
        {
            Ctx.SetOutputTexture("PTGuideAlbedo", Guides.AlbedoRoughness);
            Ctx.Blackboard.PublishPin("PTGuideAlbedo", Guides.AlbedoRoughness, static_cast<uint32>(EPinInspectMode::Albedo));
        }
        if (Guides.NormalDepth.IsValid())
        {
            Ctx.SetOutputTexture("PTGuideNormalDepth", Guides.NormalDepth);
            Ctx.Blackboard.PublishPin("PTGuideNormalDepth", Guides.NormalDepth, static_cast<uint32>(EPinInspectMode::WorldNormal));
        }
        if (Guides.MotionVector.IsValid())
        {
            Ctx.SetOutputTexture("PTMotionVector", Guides.MotionVector);
            Ctx.Blackboard.PublishPin("PTMotionVector", Guides.MotionVector, static_cast<uint32>(EPinInspectMode::MotionVector));
        }
        if (GBuffer.SceneDepth.IsValid())
        {
            Ctx.SetOutputTexture("SceneDepth", GBuffer.SceneDepth);
            Ctx.Blackboard.PublishPin("SceneDepth", GBuffer.SceneDepth, static_cast<uint32>(EPinInspectMode::SceneDepth));
        }
    });

    RegisterStageExecutor("RayTracingAccumulation", [this](FRenderStageBuildContext& Ctx)
    {
        const FRDGTextureHandle PathTracingHDR = Ctx.GetInputTexture("PathTracingHDR", "PathTracingHDR");
        FRDGTextureHandle FinalHDR = PathTracingHDR;
        FPTAccumState AccumState{};
        if (Ctx.ImplTypeName == "ProgressiveAccumulationPass" && PathTracingHDR.IsValid())
        {
            // Lightweight state hash covering lights, instance count, and PT parameters
            uint64 Hash = 1469598103934665603ull;
            auto Mix = [&](uint64 V) { Hash ^= V; Hash *= 1099511628211ull; };
            const FString CoreImpl = Ctx.GetStageImpl("RayTracingCore", "UnbiasedPathTracerPass");
            if (CoreImpl == "ReSTIRPTPass")
            {
                Mix(3ull);
                Mix(ReSTIRPTPass.SamplesPerPixel);
                Mix(ReSTIRPTPass.MaxBounces);
                Mix(ReSTIRPTPass.RRStartBounce);
                Mix(ReSTIRPTPass.EmissiveRISCandidates);
                Mix(ReSTIRPTPass.MaxTemporalM);
                Mix(ReSTIRPTPass.SpatialNeighbors);
                Mix(ReSTIRPTPass.SpatialRadiusPx);
                Mix(ReSTIRPTPass.bEnableTemporalReuse ? 1ull : 0ull);
                Mix(ReSTIRPTPass.bEnableSpatialReuse ? 1ull : 0ull);
                Mix(ReSTIRPTPass.bEnableEmissiveNEE ? 1ull : 0ull);
                Mix(ReSTIRPTPass.bEnablePSR ? 1ull : 0ull);
                Mix(static_cast<uint64>(ReSTIRPTPass.PSRRoughnessThreshold * 255.0f));
            }
            else
            {
                Mix(CoreImpl == "DirectRayTracingPass" ? 1ull : 2ull);
                Mix(UnbiasedPathTracerPass.SamplesPerPixel);
                Mix(UnbiasedPathTracerPass.MaxBounces);
                Mix(UnbiasedPathTracerPass.RRStartBounce);
                Mix(UnbiasedPathTracerPass.EmissiveRISCandidates);
                Mix(UnbiasedPathTracerPass.bEnableEmissiveNEE ? 1ull : 0ull);
                Mix(UnbiasedPathTracerPass.bEnablePSR ? 1ull : 0ull);
                Mix(static_cast<uint64>(UnbiasedPathTracerPass.PSRRoughnessThreshold * 255.0f));
            }
            Mix(Ctx.Scene.DirectionalLight.bEnabled ? 1ull : 0ull);
            Mix(static_cast<uint64>(Ctx.Scene.DirectionalLight.Intensity * 1000.0f));
            Mix(static_cast<uint64>(Ctx.Scene.PointLights.size()));
            Mix(static_cast<uint64>(Ctx.Scene.Primitives.size()));
            Mix(Ctx.GetStageImpl("DeferredDecal", "DeferredDecalPass") == "DeferredDecalPass" ? 1ull : 0ull);
            Mix(static_cast<uint64>(Ctx.Scene.Decals.size()));
            FinalHDR = ProgressiveAccumPass.AddToRDG(Ctx.Builder, PathTracingHDR, Ctx.View, Hash);
            AccumState.bActive    = true;
            AccumState.FrameCount = (ProgressiveAccumPass.GetAccumulatedFrames() > 0u)
                ? (ProgressiveAccumPass.GetAccumulatedFrames() - 1u)
                : 0u;
            AccumState.bFrozen    = ProgressiveAccumPass.IsFrozenThisFrame();
        }
        Ctx.Blackboard.Set<FPTAccumState>(AccumState);
        Ctx.SetOutputTexture("AccumulatedHDR", FinalHDR);
        Ctx.Blackboard.SetTexture("FinalHDR", FinalHDR);
        Ctx.Blackboard.PublishPin("AccumulatedHDR", FinalHDR, static_cast<uint32>(EPinInspectMode::HDRACES));
    });

    RegisterStageExecutor("RayTracingDenoiser", [this](FRenderStageBuildContext& Ctx)
    {
        FRDGTextureHandle InputHDR = Ctx.GetInputTexture("InputHDR", "AccumulatedHDR");
        if (!InputHDR.IsValid())
        {
            InputHDR = Ctx.Blackboard.GetTexture("PathTracingHDR");
        }
        const FRDGTextureHandle RawHDR = Ctx.Blackboard.GetTexture("PathTracingHDR");
        const FPathTracingGuides* Guides = Ctx.Blackboard.Find<FPathTracingGuides>();
        const FPTAccumState* AccumPtr = Ctx.Blackboard.Find<FPTAccumState>();
        const FPTAccumState AccumState = AccumPtr ? *AccumPtr : FPTAccumState{};

        FRDGTextureHandle FinalHDR = InputHDR;
        if (Ctx.ImplTypeName == "RayTracingSVGFDenoiserPass" && InputHDR.IsValid() && RawHDR.IsValid() && Guides)
        {
            FinalHDR = RayTracingSVGFDenoiserPass.AddToRDG(
                Ctx.Builder, InputHDR, RawHDR, *Guides, Ctx.View, AccumState, Ctx.FrameIndex);
        }
        else if (Ctx.ImplTypeName == "RayTracingReBLURDenoiserPass" && InputHDR.IsValid() && RawHDR.IsValid() && Guides)
        {
            FinalHDR = RayTracingReBLURDenoiserPass.AddToRDG(
                Ctx.Builder, InputHDR, RawHDR, *Guides, Ctx.View, AccumState, Ctx.FrameIndex);
        }
        else if (Ctx.ImplTypeName == "RayTracingDLRRDenoiserPass" && InputHDR.IsValid() && Guides)
        {
            FinalHDR = RayTracingDLRRDenoiserPass.AddToRDG(
                Ctx.Builder, InputHDR, *Guides, Ctx.View);
        }
        Ctx.SetOutputTexture("DenoisedHDR", FinalHDR);
        Ctx.Blackboard.SetTexture("FinalHDR", FinalHDR);
        Ctx.Blackboard.PublishPin("DenoisedHDR", FinalHDR, static_cast<uint32>(EPinInspectMode::HDRACES));
    });
}

void FRenderPipeline::ResetDefaultGraph()
{
    GraphAsset.GraphVersion = 3;
    GraphAsset.Name = "Default";
    GraphAsset.SetPipelineMode(ERenderPipelineMode::Rasterization);
    GraphAsset.ResetStages({
        { "SkeletalSkinning",       { "SkeletalSkinningPass",            40.0f, 140.0f } },
        { "DynamicWind",            { "DynamicWindPass",                 40.0f, 380.0f } },
        { "GPUSceneUpdate",         { "GPUSceneSyncPass",               320.0f, 200.0f } },
        { "Shadow",                 { "CascadedShadowPass",             600.0f,  60.0f } },
        { "Visibility",             { "GPUDrivenVisibilityPass",        600.0f, 300.0f } },
        { "DeferredDecal",          { "DeferredDecalPass",              880.0f, 300.0f } },
        { "DeferredLighting",       { "ClusteredDeferredLightingPass", 1160.0f,  80.0f } },
        { "GlobalIllumination",     { "ReSTIRGIPass",                  1160.0f, 340.0f } },
        { "SpecularReflection",     { "SpecularReflectionPass",        1440.0f,  80.0f } },
        { "GIDenoiser",             { "SVGFDenoiserPass",              1440.0f, 340.0f } },
        { "LightingComposite",      { "LightingCompositePass",         1720.0f, 210.0f } },
        { "SkyAndCloud",            { "SkyAndCloudPass",               2000.0f, 210.0f } },
        { "ParticleSimulation",     { "ParticleSimulationPass",        2000.0f, 460.0f } },
        { "Translucency",           { "TranslucencyPass",              2280.0f, 210.0f } },
        { "ParticleAndBillboard",   { "ParticleAndBillboardPass",      2560.0f, 210.0f } },
        { "TemporalAA",             { DLSSPass.IsHardwareActive() ? "DLSSPass" : "TAAPass", 2840.0f, 210.0f } },
        { "AccumulationDoF",        { "AccumulationDoFPass",           3120.0f, 210.0f } },
        { "EyeAdaptation",          { "AutoExposurePass",              3400.0f,  80.0f } },
        { "SPDBloom",               { "SPDBloomPass",                  3400.0f, 340.0f } },
        { "RayTracingCore",         { "ReSTIRPTPass",                   600.0f, 200.0f } },
        { "RayTracingAccumulation", { "ProgressiveAccumulationPass",    880.0f, 200.0f } },
        { "RayTracingDenoiser",     { "RayTracingSVGFDenoiserPass",    1160.0f, 200.0f } },
        { "PostProcess",            { "ToneMappingPass",               3680.0f, 210.0f } }
    });
    GraphAsset.SetEdges(FRenderGraphAsset::BuildDefaultEdges(ERenderPipelineMode::Rasterization));
}

bool FRenderPipeline::LoadGraphAsset(const FString& FilePath)
{
    return GraphAsset.LoadFromFile(FilePath);
}

bool FRenderPipeline::SaveGraphAsset(const FString& FilePath) const
{
    return GraphAsset.SaveToFile(FilePath);
}

const FRenderPass* FRenderPipeline::GetPassByTypeName(const FString& StageId, const FString& TypeName) const
{
    const auto It = PassRegistry.find(TypeName);
    if (It != PassRegistry.end())
    {
        return It->second;
    }
    const auto NullIt = NullPasses.find(StageId);
    return (NullIt != NullPasses.end()) ? NullIt->second.get() : nullptr;
}

const FRenderPass* FRenderPipeline::GetActivePass(const FString& StageId) const
{
    const FString Impl = GraphAsset.GetStageImpl(StageId, "NullRenderPass");
    return GetPassByTypeName(StageId, Impl);
}

FString FRenderPipeline::ApplyStageImplWithCoupling(const FString& StageId, const FString& NewImpl)
{
    const FString PrevTAA = GraphAsset.GetStageImpl("TemporalAA", "DLSSPass");
    const FString PrevGI  = GraphAsset.GetStageImpl("GIDenoiser", "SVGFDenoiserPass");
    if (PrevGI == "SVGFDenoiserPass" || PrevGI == "ReLAXDenoiserPass" || PrevGI == "BilateralDenoiserPass")
    {
        LastTraditionalGIDenoiser = PrevGI;
    }

    GraphAsset.SetStageImpl(StageId, NewImpl);
    FString Hint;

    if (StageId == "TemporalAA" && NewImpl == "DLRRDenoiserPass")
    {
        if (GraphAsset.GetStageImpl("GIDenoiser") != "NullRenderPass")
        {
            GraphAsset.SetStageImpl("GIDenoiser", "NullRenderPass");
            Hint = "已自动置空独立 GI 降噪（由 DLRR 统一重建）";
        }
    }
    else if (StageId == "TemporalAA" && PrevTAA == "DLRRDenoiserPass" && NewImpl != "DLRRDenoiserPass")
    {
        if (GraphAsset.GetStageImpl("GIDenoiser") == "NullRenderPass")
        {
            const FString RestoreGI = (!LastTraditionalGIDenoiser.empty() && LastTraditionalGIDenoiser != "NullRenderPass")
                ? LastTraditionalGIDenoiser
                : FString("SVGFDenoiserPass");
            GraphAsset.SetStageImpl("GIDenoiser", RestoreGI);
            Hint = "已自动恢复 GI 降噪 (" + RestoreGI + ")";
        }
    }
    else if (StageId == "GIDenoiser" && NewImpl != "NullRenderPass" && NewImpl != "DLRRDenoiserPass")
    {
        LastTraditionalGIDenoiser = NewImpl;
        if (PrevTAA == "DLRRDenoiserPass")
        {
            const FString FallbackTAA = DLSSPass.IsHardwareActive() ? "DLSSPass" : "TAAPass";
            GraphAsset.SetStageImpl("TemporalAA", FallbackTAA);
            Hint = "已自动将 TemporalAA 切回 " + FallbackTAA;
        }
    }

    ResetHistoryResources();
    if (StageId == "GIDenoiser" || StageId == "TemporalAA" || StageId == "RayTracingDenoiser")
    {
        FNvidiaDLSSContext::Get().RequestHistoryReset();
    }
    return Hint;
}

void FRenderPipeline::BuildFrame(
    FRDGBuilder& Builder,
    const FScene& Scene,
    FGPUScene& GPUScene,
    const FSceneView& View,
    FRDGTextureHandle OutputTarget,
    EPinInspectMode InspectMode,
    const FString& InspectPinName,
    uint64 FrameIndex,
    const TMap<FString, FString>* InStageImplsSnapshot,
    ERenderPipelineMode InPipelineMode,
    bool bUseAssetMode)
{
    BuildFrameForViewport("Main", Builder, Scene, GPUScene, View, OutputTarget, InspectMode, InspectPinName, FrameIndex, InStageImplsSnapshot, InPipelineMode, bUseAssetMode);
}

void FRenderPipeline::BuildFrameForViewport(
    const FString& ViewportId,
    FRDGBuilder& Builder,
    const FScene& Scene,
    FGPUScene& GPUScene,
    const FSceneView& View,
    FRDGTextureHandle OutputTarget,
    EPinInspectMode InspectMode,
    const FString& InspectPinName,
    uint64 FrameIndex,
    const TMap<FString, FString>* InStageImplsSnapshot,
    ERenderPipelineMode InPipelineMode,
    bool bUseAssetMode)
{
    if (!bInitialized)
    {
        return;
    }
    if (bPendingHistoryReset.exchange(false, std::memory_order_acq_rel))
    {
        ResetHistoryResources_RenderThread();
    }

    // Use immutable per-frame snapshots passed from GameThread (never race on GraphAsset)
    const ERenderPipelineMode ActiveMode = bUseAssetMode ? GraphAsset.GetPipelineMode() : InPipelineMode;
    const TMap<FString, FString> LocalSnapshot = InStageImplsSnapshot ? TMap<FString, FString>{} : GraphAsset.SnapshotStageImpls();
    const TMap<FString, FString>& StageImpls = InStageImplsSnapshot ? *InStageImplsSnapshot : LocalSnapshot;
    const TArray<FRenderGraphEdge> EdgesSnapshot = GraphAsset.SnapshotEdges();
    FRenderViewportState& VPState = ViewportStates[ViewportId];
    FRDGBlackboard Blackboard;

    // Gather active stage slots in the ACTIVE pipeline domain and sort topologically via directed edges
    const auto& Slots = FRenderStageRegistry::Get().GetAllStageSlots();
    TMap<FString, const FRenderStageSlot*> SlotLookup;
    TArray<FString> ActiveStageIds;
    ActiveStageIds.reserve(Slots.size());
    for (const auto& Slot : Slots)
    {
        if (Slot.StageId == "PostProcess" || !IsStageActiveInMode(Slot.Domain, ActiveMode))
        {
            continue;
        }
        SlotLookup[Slot.StageId] = &Slot;
        ActiveStageIds.push_back(Slot.StageId);
    }

    const TArray<FString> OrderedStageIds = GraphAsset.ComputeTopologicalStageOrder(ActiveStageIds);

    // Dual-resolution + negative MipLodBias + scaled Halton phase count for hardware DLSS-SR / unified DLRR
    FSceneView RenderView = View;
    RenderView.RenderSize = View.ViewportSize;
    RenderView.DisplaySize = View.ViewportSize;
    const auto ItTAA = StageImpls.find("TemporalAA");
    const bool bUseUnifiedDLRR = (ActiveMode == ERenderPipelineMode::Rasterization) &&
                                 (ItTAA != StageImpls.end() && ItTAA->second == "DLRRDenoiserPass") &&
                                 DLRRPass.IsHardwareActive();
    const bool bUseDLSSSR = !bUseUnifiedDLRR &&
                            (ActiveMode == ERenderPipelineMode::Rasterization) &&
                            (ItTAA != StageImpls.end() && ItTAA->second == "DLSSPass") &&
                            DLSSPass.IsHardwareActive();
    const bool bUseTSRDualRes = !bUseUnifiedDLRR && !bUseDLSSSR &&
                                (ActiveMode == ERenderPipelineMode::Rasterization) &&
                                (ItTAA != StageImpls.end() && ItTAA->second == "TSRPass") &&
                                TSRPass.RenderScale > 0.1f && TSRPass.RenderScale < 0.999f;
    if (bUseUnifiedDLRR || bUseDLSSSR || bUseTSRDualRes)
    {
        FIntPoint RenSize = View.ViewportSize;
        float MipLodBias = 0.0f;
        uint32 HaltonPhaseCount = 16u;
        if (bUseTSRDualRes)
        {
            const float Scale = std::clamp(TSRPass.RenderScale, 0.25f, 1.0f);
            RenSize = {
                std::max(1, static_cast<int32>(std::round(static_cast<float>(View.ViewportSize.X) * Scale))),
                std::max(1, static_cast<int32>(std::round(static_cast<float>(View.ViewportSize.Y) * Scale)))
            };
            MipLodBias = std::log2(Scale);
            HaltonPhaseCount = std::max(8u, static_cast<uint32>(std::round(8.0f / (Scale * Scale))));
        }
        else
        {
            auto& Ngx = FNvidiaDLSSContext::Get();
            const FDLSSOptimalSettings Opt = bUseUnifiedDLRR
                ? Ngx.GetOptimalRayReconSettings(View.ViewportSize, Ngx.GetQualityMode())
                : Ngx.GetOptimalSettings(View.ViewportSize, Ngx.GetQualityMode());
            RenSize = Opt.RenderSize;
            MipLodBias = Opt.MipLodBias;
            HaltonPhaseCount = std::max(8u, Opt.HaltonPhaseCount);
        }
        RenderView.RenderSize = RenSize;
        RenderView.DisplaySize = View.ViewportSize;
        RenderView.MipLodBias = MipLodBias;
        RenderView.HaltonPhaseCount = HaltonPhaseCount;

        if (RenSize.X > 0 && RenSize.Y > 0)
        {
            auto EvalHalton = [](uint32 Index, uint32 Base) -> float
            {
                float Result = 0.0f;
                float F = 1.0f / static_cast<float>(Base);
                uint32 I = Index;
                while (I > 0u)
                {
                    Result += F * static_cast<float>(I % Base);
                    I /= Base;
                    F /= static_cast<float>(Base);
                }
                return Result;
            };

            const FVector2D OldJitter = RenderView.JitterOffset;
            const bool bJitterActive = (std::abs(OldJitter.X) > 1e-8f || std::abs(OldJitter.Y) > 1e-8f);
            FVector2D NewJitter = OldJitter;
            if (bJitterActive)
            {
                const uint32 SampleIdx = (RenderView.JitterFrameIndex % RenderView.HaltonPhaseCount) + 1u;
                const float Hx = EvalHalton(SampleIdx, 2u) - 0.5f;
                const float Hy = EvalHalton(SampleIdx, 3u) - 0.5f;
                NewJitter = FVector2D(
                    (2.0f * Hx) / static_cast<float>(RenSize.X),
                    (2.0f * Hy) / static_cast<float>(RenSize.Y));
            }
            RenderView.ViewportSize = RenSize;
            RenderView.JitterOffset = NewJitter;
            RenderView.ProjMatrix.M[2][0] += (NewJitter.X - OldJitter.X);
            RenderView.ProjMatrix.M[2][1] += (NewJitter.Y - OldJitter.Y);
            RenderView.ViewProjMatrix = RenderView.ProjMatrix * RenderView.ViewMatrix;
            RenderView.InvViewProjMatrix = RenderView.ViewProjMatrix.Inverted();
        }
    }
    Blackboard.Set<FIntPoint>(View.ViewportSize);

    for (const FString& StageId : OrderedStageIds)
    {
        auto ItSlot = SlotLookup.find(StageId);
        auto ItExec = StageExecutors.find(StageId);
        if (ItSlot == SlotLookup.end() || ItExec == StageExecutors.end() || !ItExec->second)
        {
            continue;
        }
        auto ItImpl = StageImpls.find(StageId);
        const FString ImplName = (ItImpl != StageImpls.end() && !ItImpl->second.empty())
            ? ItImpl->second
            : ItSlot->second->DefaultPassTypeName;

        FRenderStageBuildContext Ctx{
            Builder,
            Blackboard,
            Scene,
            GPUScene,
            RenderView,
            VPState,
            StageImpls,
            EdgesSnapshot,
            StageId,
            ImplName,
            FrameIndex
        };
        {
            FRDGBuilder::FRDGStageScope StageScope(Builder, StageId);
            ItExec->second(Ctx);
        }
    }

    // Publish latest available pin names for the editor UI
    {
        TArray<FString> PinNames;
        PinNames.reserve(Blackboard.GetPublishedPins().size());
        for (const auto& Pin : Blackboard.GetPublishedPins())
        {
            PinNames.push_back(Pin.Name);
        }
        std::lock_guard<std::mutex> Lock(DebugSnapshotMutex);
        LatestPublishedPinNames = std::move(PinNames);
    }

    // Unified Blackboard-driven Pin Inspection routing
    if (!InspectPinName.empty())
    {
        if (const FPublishedPinInfo* Pin = Blackboard.FindPin(InspectPinName))
        {
            const EPinInspectMode EffectiveMode = (InspectMode == EPinInspectMode::RawPassthrough)
                ? static_cast<EPinInspectMode>(Pin->InspectMode)
                : InspectMode;
            FRDGBuilder::FRDGStageScope StageScope(Builder, "Debug");
            PinInspectPass.AddToRDG(Builder, Pin->Texture, OutputTarget, View, EffectiveMode, ToneMapPass.Exposure);
            return;
        }
    }

    // Resolve PostProcess input via directed edges with FinalHDR blackboard fallback
    FRDGTextureHandle FinalHDR;
    for (const auto& Edge : EdgesSnapshot)
    {
        if (Edge.ToStage == "PostProcess" && Edge.ToPin == "FinalHDR")
        {
            FinalHDR = Blackboard.GetTexture(FRenderGraphAsset::MakePinKey(Edge.FromStage, Edge.FromPin));
            if (FinalHDR.IsValid())
            {
                break;
            }
        }
    }
    if (!FinalHDR.IsValid())
    {
        FinalHDR = Blackboard.GetTexture("FinalHDR");
    }

    const FRDGTextureHandle BloomHDR = Blackboard.GetTexture("BloomHDR");
    const FRDGBufferHandle ExposureStateBuf = Blackboard.GetBuffer("ExposureStateBuffer");

    // Final PostProcess stage
    {
        FRDGBuilder::FRDGStageScope StageScope(Builder, "PostProcess");
        auto ItPP = StageImpls.find("PostProcess");
        const FString PPImpl = (ItPP != StageImpls.end() && !ItPP->second.empty()) ? ItPP->second : "ToneMappingPass";
        if (PPImpl == "ToneMappingPass")
        {
            ToneMapPass.AddToRDG(Builder, FinalHDR, OutputTarget, View, BloomHDR, ExposureStateBuf,
                /*bExternalBloomControlled=*/true, SPDBloomPass.BloomIntensity);
        }
        else
        {
            PinInspectPass.AddToRDG(Builder, FinalHDR, OutputTarget, View, EPinInspectMode::RawPassthrough, ToneMapPass.Exposure);
        }
    }
}

void FRenderPipeline::SetLatestCompiledGraph(FRDGCompiledGraphSnapshot Snapshot)
{
    std::lock_guard<std::mutex> Lock(DebugSnapshotMutex);
    LatestCompiledGraph = std::move(Snapshot);
}

FRDGCompiledGraphSnapshot FRenderPipeline::GetLatestCompiledGraph() const
{
    std::lock_guard<std::mutex> Lock(DebugSnapshotMutex);
    return LatestCompiledGraph;
}

void FRenderPipeline::SetLatestExecutedReport(FRDGExecutedFrameReport Report)
{
    std::lock_guard<std::mutex> Lock(DebugSnapshotMutex);
    LatestExecutedReport = std::move(Report);
}

FRDGExecutedFrameReport FRenderPipeline::GetLatestExecutedReport() const
{
    std::lock_guard<std::mutex> Lock(DebugSnapshotMutex);
    return LatestExecutedReport;
}

TArray<FString> FRenderPipeline::GetPublishedPinNames() const
{
    std::lock_guard<std::mutex> Lock(DebugSnapshotMutex);
    return LatestPublishedPinNames;
}

TArray<FStageRuntimeStats> FRenderPipeline::GatherStageStats(const FDynamicRHI& RHI, const FIntPoint& ViewportSize) const
{
    const FRDGExecutedFrameReport Report = GetLatestExecutedReport();

    // Group 1:1 executed RDG passes by StageId in actual execution order
    TMap<FString, TArray<const FRDGExecutedPassInfo*>> StageToPasses;
    TArray<FString> ExtraStageIds;
    for (const auto& P : Report.Passes)
    {
        const FString Key = P.StageId.empty() ? FString("Other") : P.StageId;
        StageToPasses[Key].push_back(&P);
    }

    auto PopulateStageFromExecuted = [&](FStageRuntimeStats& S, const TArray<const FRDGExecutedPassInfo*>& ExecPasses)
    {
        float TotalMs = 0.0f;
        TMap<FString, uint64> UniqueTransient;
        TMap<FString, uint64> UniquePersistent;

        for (const auto* P : ExecPasses)
        {
            FSubPassGpuTiming Sub;
            Sub.ExecutionOrderIndex = P->ExecutionOrderIndex;
            Sub.PassName = P->PassName;
            Sub.TimestampKey = P->TimestampKey;
            Sub.ExecKind = P->ExecKind;
            Sub.RenderPassCount = P->RenderPassCount;
            Sub.DrawCalls = P->DrawCalls;
            Sub.Dispatches = P->Dispatches;
            Sub.TransferOps = P->TransferOps;
            Sub.TransientBytes = P->TransientBytes;
            Sub.PersistentBytes = P->PersistentBytes;
            Sub.Inputs = P->Inputs;
            Sub.Outputs = P->Outputs;
            Sub.SubOps = P->SubOps;

            float PassMs = 0.0f;
            if (RHI.TryGetPassGpuTimeMs(P->TimestampKey, PassMs))
            {
                Sub.GpuTimeMs = PassMs;
                TotalMs += PassMs;
            }
            for (const auto& R : P->Inputs)
            {
                if (R.bIsTransient) UniqueTransient[R.Name] = std::max(UniqueTransient[R.Name], R.SizeBytes);
                else UniquePersistent[R.Name] = std::max(UniquePersistent[R.Name], R.SizeBytes);
            }
            for (const auto& R : P->Outputs)
            {
                if (R.bIsTransient) UniqueTransient[R.Name] = std::max(UniqueTransient[R.Name], R.SizeBytes);
                else UniquePersistent[R.Name] = std::max(UniquePersistent[R.Name], R.SizeBytes);
            }
            S.SubPassTimings.push_back(std::move(Sub));
        }

        S.GpuTimeMs = TotalMs;
        uint64 StageTrans = 0;
        for (const auto& KV : UniqueTransient) StageTrans += KV.second;
        S.TransientBytes = StageTrans;

        if (S.Footprint.GpuPersistentBytes == 0 && !UniquePersistent.empty())
        {
            uint64 StagePers = 0;
            for (const auto& KV : UniquePersistent) StagePers += KV.second;
            S.Footprint.GpuPersistentBytes = StagePers;
        }
    };

    TArray<FStageRuntimeStats> Out;
    TMap<FString, bool> EmittedStages;
    const ERenderPipelineMode ActiveMode = GraphAsset.GetPipelineMode();
    for (const auto& Slot : FRenderStageRegistry::Get().GetAllStageSlots())
    {
        if (!IsStageActiveInMode(Slot.Domain, ActiveMode))
        {
            continue;
        }
        EmittedStages[Slot.StageId] = true;
        FStageRuntimeStats S;
        S.StageId = Slot.StageId;
        S.ImplTypeName = GraphAsset.GetStageImpl(Slot.StageId, "NullRenderPass");
        const FRenderPass* Pass = GetActivePass(Slot.StageId);
        if (Pass)
        {
            S.DisplayName = Pass->GetDesc().DisplayName;
            S.bIsNull = Pass->GetDesc().bIsNullImplementation;
            S.Footprint = Pass->GetMemoryFootprint(ViewportSize);
        }
        else
        {
            S.DisplayName = LOCTEXT("Stage_NullPass", "空实现 (关闭 / 零开销直通)");
            S.bIsNull = true;
        }

        auto ItExec = StageToPasses.find(Slot.StageId);
        if (ItExec != StageToPasses.end() && !ItExec->second.empty())
        {
            S.bIsNull = false;
            PopulateStageFromExecuted(S, ItExec->second);
        }
        Out.push_back(std::move(S));
    }

    // Append any non-registered executed stages (e.g., EditorUI, Debug, Other) in order
    for (const auto& P : Report.Passes)
    {
        const FString Key = P.StageId.empty() ? FString("Other") : P.StageId;
        if (EmittedStages.find(Key) != EmittedStages.end())
        {
            continue;
        }
        EmittedStages[Key] = true;
        FStageRuntimeStats S;
        S.StageId = Key;
        S.ImplTypeName = Key;
        S.DisplayName = FText::FromString(Key);
        S.bIsNull = false;
        auto ItExec = StageToPasses.find(Key);
        if (ItExec != StageToPasses.end())
        {
            PopulateStageFromExecuted(S, ItExec->second);
        }
        Out.push_back(std::move(S));
    }
    return Out;
}
