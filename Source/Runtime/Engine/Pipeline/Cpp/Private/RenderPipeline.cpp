#include "RenderPipeline.h"
#include "DynamicRHI.h"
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
        !StdDeferredPass.Initialize(RHI) ||
        !ClusteredDeferredPass.Initialize(RHI) ||
        !SSGIPass.Initialize(RHI) ||
        !DDGIPass.Initialize(RHI) ||
        !ReSTIRGIPass.Initialize(RHI) ||
        !SVGFDenoiserPass.Initialize(RHI) ||
        !ReLAXDenoiserPass.Initialize(RHI) ||
        !BilateralDenoiserPass.Initialize(RHI) ||
        !DLRRPass.Initialize(RHI) ||
        !LightingCompositePass.Initialize(RHI) ||
        !SkyAndCloudPass.Initialize(RHI) ||
        !TranslucencyPass.Initialize(RHI) ||
        !ParticleAndBillboardPass.Initialize(RHI) ||
        !TAAPass.Initialize(RHI) ||
        !DLSSPass.Initialize(RHI) ||
        !UnbiasedPathTracerPass.Initialize(RHI) ||
        !ProgressiveAccumPass.Initialize(RHI) ||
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
        GraphAsset.EnsureStageEntry("TemporalAA", "TAAPass", 1880.0f, 200.0f);
        float PX = 0.0f, PY = 0.0f;
        if (GraphAsset.GetStagePos("PostProcess", PX, PY) && PX < 2100.0f)
        {
            GraphAsset.SetStagePos("PostProcess", 2140.0f, PY);
        }
    }

    GraphAsset.EnsureStageEntry("RayTracingCore", "UnbiasedPathTracerPass", 340.0f, 200.0f);
    GraphAsset.EnsureStageEntry("RayTracingAccumulation", "ProgressiveAccumulationPass", 660.0f, 200.0f);
    bInitialized = true;
    return true;
}

void FRenderPipeline::ResetHistoryResources()
{
    SkeletalSkinningPass.ResetHistoryResources();
    SSGIPass.ResetHistoryResources();
    ReSTIRGIPass.ResetHistoryResources();
    SVGFDenoiserPass.ResetHistoryResources();
    ReLAXDenoiserPass.ResetHistoryResources();
    TAAPass.ResetHistoryResources();
    ProgressiveAccumPass.ResetHistoryResources();
    for (auto& [Id, State] : ViewportStates)
    {
        State.Reset();
    }
    ViewportStates.clear();
}

void FRenderPipeline::Shutdown()
{
    ResetHistoryResources();
    PinInspectPass.Shutdown();
    ToneMapPass.Shutdown();
    ProgressiveAccumPass.Shutdown();
    UnbiasedPathTracerPass.Shutdown();
    DLSSPass.Shutdown();
    TAAPass.Shutdown();
    ParticleAndBillboardPass.Shutdown();
    TranslucencyPass.Shutdown();
    SkyAndCloudPass.Shutdown();
    LightingCompositePass.Shutdown();
    DLRRPass.Shutdown();
    BilateralDenoiserPass.Shutdown();
    ReLAXDenoiserPass.Shutdown();
    SVGFDenoiserPass.Shutdown();
    ReSTIRGIPass.Shutdown();
    DDGIPass.Shutdown();
    SSGIPass.Shutdown();
    ClusteredDeferredPass.Shutdown();
    StdDeferredPass.Shutdown();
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

    auto AddStage = [&](const FString& Id, FText Name, bool bAllowNull, EPipelineDomain Domain, const FString& DefaultImpl, TArray<FString> Impls)
    {
        FRenderStageSlot Slot;
        Slot.StageId = Id;
        Slot.DisplayName = Name;
        Slot.bAllowNullImplementation = bAllowNull;
        Slot.Domain = Domain;
        Slot.DefaultPassTypeName = DefaultImpl;
        Slot.AvailablePassTypeNames = std::move(Impls);
        Reg.RegisterStageSlot(Slot);
        NullPasses.emplace(Id, std::make_unique<FNullRenderPass>(Id));
    };

    AddStage("SkeletalSkinning",       LOCTEXT("Stage_Skinning", "骨骼蒙皮阶段"),           true,  EPipelineDomain::Shared,        "SkeletalSkinningPass",         { "SkeletalSkinningPass" });
    AddStage("Visibility",             LOCTEXT("Stage_Visibility", "可见性阶段"),           false, EPipelineDomain::Rasterization, "GPUDrivenVisibilityPass",      { "GPUDrivenVisibilityPass", "ForwardVisibilityPass" });
    AddStage("DeferredDecal",          LOCTEXT("Stage_Decal", "延迟贴花阶段"),              true,  EPipelineDomain::Shared,        "DeferredDecalPass",            { "DeferredDecalPass" });
    AddStage("Shadow",                 LOCTEXT("Stage_Shadow", "阴影阶段"),                 true,  EPipelineDomain::Rasterization, "CascadedShadowPass",           { "CascadedShadowPass" });
    AddStage("DeferredLighting",       LOCTEXT("Stage_DeferredLighting", "延迟光照阶段"),   false, EPipelineDomain::Rasterization, "ClusteredDeferredLightingPass",{ "ClusteredDeferredLightingPass", "StandardDeferredLightingPass" });
    AddStage("GlobalIllumination",     LOCTEXT("Stage_GlobalIllumination", "全局光照阶段"), true,  EPipelineDomain::Rasterization, "ReSTIRGIPass",                  { "ReSTIRGIPass", "HybridGIPass", "SSGIPass", "DDGIPass" });
    AddStage("GIDenoiser",             LOCTEXT("Stage_GIDenoiser", "GI 降噪阶段"),          true,  EPipelineDomain::Rasterization, "SVGFDenoiserPass",              { "SVGFDenoiserPass", "ReLAXDenoiserPass", "BilateralDenoiserPass", "DLRRDenoiserPass" });
    AddStage("LightingComposite",      LOCTEXT("Stage_Composite", "光照合成阶段"),          true,  EPipelineDomain::Rasterization, "LightingCompositePass",         { "LightingCompositePass" });
    AddStage("RayTracingCore",         LOCTEXT("Stage_RTCore", "光追核心阶段"),             false, EPipelineDomain::RayTracing,    "UnbiasedPathTracerPass",       { "UnbiasedPathTracerPass", "DirectRayTracingPass" });
    AddStage("RayTracingAccumulation", LOCTEXT("Stage_RTAccum", "光追累积阶段"),            true,  EPipelineDomain::RayTracing,    "ProgressiveAccumulationPass",  { "ProgressiveAccumulationPass" });
    AddStage("SkyAndCloud",            LOCTEXT("Stage_SkyCloud", "大气与体积云阶段"),       true,  EPipelineDomain::Shared,        "SkyAndCloudPass",              { "SkyAndCloudPass" });
    AddStage("Translucency",           LOCTEXT("Stage_Translucency", "半透明阶段"),         true,  EPipelineDomain::Shared,        "TranslucencyPass",             { "TranslucencyPass" });
    AddStage("ParticleAndBillboard",   LOCTEXT("Stage_Particle", "粒子与公告牌阶段"),       true,  EPipelineDomain::Shared,        "ParticleAndBillboardPass",     { "ParticleAndBillboardPass" });
    AddStage("TemporalAA",             LOCTEXT("Stage_TemporalAA", "时域抗锯齿阶段"),       true,  EPipelineDomain::Rasterization, "TAAPass",                      { "TAAPass", "DLSSPass" });
    AddStage("PostProcess",            LOCTEXT("Stage_PostProcess", "后处理链阶段"),        true,  EPipelineDomain::Shared,        "ToneMappingPass",              { "ToneMappingPass" });
}

void FRenderPipeline::RegisterBuiltinPasses()
{
    RegisterPassInstance("SkeletalSkinningPass", &SkeletalSkinningPass,
        { "Skeletal_ComputeSkinning", "Skeletal_GBufferDraw", "Vegetation_GBufferDraw" });
    RegisterPassInstance("ForwardVisibilityPass", &ForwardVisPass,
        { "ForwardVisibilityPass" });
    RegisterPassInstance("GPUDrivenVisibilityPass", &GPUDrivenVisPass,
        { "GPUDriven_Phase1_CullAndRaster", "GPUDriven_BuildHiZ_Phase1", "GPUDriven_Phase2_Disocclusion", "GPUDriven_BuildHiZ_Final", "GPUDriven_VisibilityResolve" });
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
        { "SSGI_RayMarch", "SSGI_TemporalFilter", "SSGI_SpatialDenoise_0", "SSGI_SpatialDenoise_1", "SSGI_SpatialDenoise_2" });
    RegisterPassInstance("DDGIPass", &DDGIPass,
        { "DDGI_RayTrace", "DDGI_UpdateIrradiance", "DDGI_UpdateVisibility", "DDGI_Evaluate" });
    RegisterPassInstance("HybridGIPass", &HybridGIPass,
        { "SSGI_RayMarch", "SSGI_TemporalFilter", "SSGI_SpatialDenoise_0", "SSGI_SpatialDenoise_1", "SSGI_SpatialDenoise_2",
          "DDGI_RayTrace", "DDGI_UpdateIrradiance", "DDGI_UpdateVisibility", "DDGI_Evaluate" });
    RegisterPassInstance("ReSTIRGIPass", &ReSTIRGIPass,
        { "ReSTIRGI_InitialSample", "ReSTIRGI_TemporalReuse", "ReSTIRGI_SpatialReuse_0", "ReSTIRGI_SpatialReuse_1",
          "ReSTIRGI_Resolve", "ReSTIRGI_Atrous_0", "ReSTIRGI_Atrous_1", "ReSTIRGI_Atrous_2" });
    RegisterPassInstance("SVGFDenoiserPass", &SVGFDenoiserPass,
        { "SVGF_Temporal", "SVGF_Atrous_0", "SVGF_Atrous_1", "SVGF_Atrous_2", "SVGF_Atrous_3" });
    RegisterPassInstance("ReLAXDenoiserPass", &ReLAXDenoiserPass,
        { "ReLAX_Temporal", "ReLAX_Atrous_0", "ReLAX_Atrous_1", "ReLAX_Atrous_2" });
    RegisterPassInstance("BilateralDenoiserPass", &BilateralDenoiserPass,
        { "Bilateral_Pass0", "Bilateral_Pass1" });
    RegisterPassInstance("DLRRDenoiserPass", &DLRRPass,
        { "DLRR_GuidePack", "NVIDIA_DLRR_Evaluate" });
    RegisterPassInstance("LightingCompositePass", &LightingCompositePass,
        { "LightingCompositePass" });
    RegisterPassInstance("SkyAndCloudPass", &SkyAndCloudPass,
        { "SkyAndCloudPass" });
    RegisterPassInstance("TranslucencyPass", &TranslucencyPass,
        { "TranslucencyPass" });
    RegisterPassInstance("ParticleAndBillboardPass", &ParticleAndBillboardPass,
        { "Particle_Simulate", "Particle_RenderBillboards", "Billboard_Render" });
    RegisterPassInstance("TAAPass", &TAAPass,
        { "TAA_Resolve", "TAA_RCAS" });
    RegisterPassInstance("DLSSPass", &DLSSPass,
        { "NVIDIA_DLSS_SR_Evaluate" });
    RegisterPassInstance("UnbiasedPathTracerPass", &UnbiasedPathTracerPass,
        { "PurePathTracingPass", "PurePathTracing_DepthBlit" });
    RegisterPassInstance("DirectRayTracingPass", &DirectRayTracingPass,
        { "PurePathTracingPass", "PurePathTracing_DepthBlit" });
    RegisterPassInstance("ProgressiveAccumulationPass", &ProgressiveAccumPass,
        { "PurePathTracing_Accumulate" });
    RegisterPassInstance("ToneMappingPass", &ToneMapPass,
        { "Bloom_Extract",
          "Bloom_Downsample_1", "Bloom_Downsample_2", "Bloom_Downsample_3", "Bloom_Downsample_4",
          "Bloom_Upsample_3", "Bloom_Upsample_2", "Bloom_Upsample_1", "Bloom_Upsample_0",
          "ToneMappingPass" });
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

    RegisterStageExecutor("Visibility", [this](FRenderStageBuildContext& Ctx)
    {
        if (GDynamicRHI)
        {
            Ctx.GPUScene.AddDynamicSyncToRDG(Ctx.Builder, *GDynamicRHI, Ctx.Scene, SkeletalSkinningPass.GetRTInputs(), Ctx.FrameIndex);
        }

        auto& State = Ctx.Blackboard.GetOrCreate<FFramePipelineState>();
        const bool bUseGPUDriven = (Ctx.ImplTypeName != "ForwardVisibilityPass") && Ctx.GPUScene.IsValid();
        State.GBuffer = bUseGPUDriven
            ? GPUDrivenVisPass.AddToRDG(Ctx.Builder, Ctx.GPUScene, Ctx.View, &State.HiZHandle, Ctx.FrameIndex, &Ctx.Scene)
            : ForwardVisPass.AddToRDG(Ctx.Builder, Ctx.Scene, Ctx.View, Ctx.FrameIndex);

        if (Ctx.GetStageImpl("SkeletalSkinning", "SkeletalSkinningPass") == "SkeletalSkinningPass")
        {
            SkeletalSkinningPass.AddGBufferDrawToRDG(Ctx.Builder, State.GBuffer, Ctx.Scene, Ctx.View, Ctx.FrameIndex);
        }
        VegetationPass.AddToRDG(Ctx.Builder, State.GBuffer, Ctx.Scene, Ctx.View, Ctx.FrameIndex);

        Ctx.Blackboard.SetTexture("GBufferA", State.GBuffer.GBufferA);
        Ctx.Blackboard.SetTexture("GBufferB", State.GBuffer.GBufferB);
        Ctx.Blackboard.SetTexture("SceneDepth", State.GBuffer.SceneDepth);
        Ctx.Blackboard.SetTexture("MotionVector", State.GBuffer.MotionVector);
        Ctx.Blackboard.SetTexture("HiZPyramid", State.HiZHandle);

        Ctx.Blackboard.PublishPin("GBufferA", State.GBuffer.GBufferA, static_cast<uint32>(EPinInspectMode::Albedo));
        Ctx.Blackboard.PublishPin("Albedo", State.GBuffer.GBufferA, static_cast<uint32>(EPinInspectMode::Albedo));
        Ctx.Blackboard.PublishPin("Metallic", State.GBuffer.GBufferA, static_cast<uint32>(EPinInspectMode::Albedo));
        Ctx.Blackboard.PublishPin("GBufferB", State.GBuffer.GBufferB, static_cast<uint32>(EPinInspectMode::WorldNormal));
        Ctx.Blackboard.PublishPin("Roughness", State.GBuffer.GBufferB, static_cast<uint32>(EPinInspectMode::WorldNormal));
        Ctx.Blackboard.PublishPin("SceneDepth", State.GBuffer.SceneDepth, static_cast<uint32>(EPinInspectMode::SceneDepth));
        Ctx.Blackboard.PublishPin("MotionVector", State.GBuffer.MotionVector, static_cast<uint32>(EPinInspectMode::MotionVector));
        if (State.HiZHandle.IsValid())
        {
            Ctx.Blackboard.PublishPin("HiZPyramid", State.HiZHandle, static_cast<uint32>(EPinInspectMode::HiZPyramid));
        }
    });

    RegisterStageExecutor("DeferredDecal", [this](FRenderStageBuildContext& Ctx)
    {
        if (Ctx.ImplTypeName == "DeferredDecalPass")
        {
            auto& State = Ctx.Blackboard.GetOrCreate<FFramePipelineState>();
            // In RayTracing mode there is no GBuffer; decals are evaluated directly inside PathTracing.usf
            if (State.GBuffer.GBufferA.IsValid())
            {
                DeferredDecalPass.AddToRDG(Ctx.Builder, State.GBuffer, Ctx.Scene, Ctx.View, Ctx.FrameIndex);
            }
        }
    });

    RegisterStageExecutor("Shadow", [this](FRenderStageBuildContext& Ctx)
    {
        if (Ctx.ImplTypeName == "CascadedShadowPass")
        {
            auto& State = Ctx.Blackboard.GetOrCreate<FFramePipelineState>();
            State.ShadowData = CascadedShadowPass.AddToRDG(
                Ctx.Builder, Ctx.Scene, Ctx.View, Ctx.FrameIndex,
                &SkeletalSkinningPass.GetShadowDrawItems(), &Ctx.GPUScene);
            State.bHasShadow = true;
            Ctx.Blackboard.SetTexture("ShadowAtlas", State.ShadowData.ShadowAtlas);
            Ctx.Blackboard.PublishPin("ShadowAtlas", State.ShadowData.ShadowAtlas, static_cast<uint32>(EPinInspectMode::ShadowAtlas));
        }
    });

    RegisterStageExecutor("DeferredLighting", [this](FRenderStageBuildContext& Ctx)
    {
        auto& State = Ctx.Blackboard.GetOrCreate<FFramePipelineState>();
        const FString CompImpl = Ctx.GetStageImpl("LightingComposite", "LightingCompositePass");
        const FString GIImpl = Ctx.GetStageImpl("GlobalIllumination", "ReSTIRGIPass");
        State.bUseComposite = (CompImpl == "LightingCompositePass");
        if (GIImpl == "SSGIPass")          State.GIMode = EGIBlendMode::SSGI;
        else if (GIImpl == "DDGIPass")     State.GIMode = EGIBlendMode::DDGI;
        else if (GIImpl == "HybridGIPass") State.GIMode = EGIBlendMode::Hybrid;
        else if (GIImpl == "ReSTIRGIPass") State.GIMode = EGIBlendMode::ReSTIRGI;
        else                               State.GIMode = EGIBlendMode::Off;

        State.bUseSSGI = (State.GIMode == EGIBlendMode::SSGI || State.GIMode == EGIBlendMode::Hybrid);
        State.bUseDDGI = (State.GIMode == EGIBlendMode::DDGI || State.GIMode == EGIBlendMode::Hybrid);
        State.bUseReSTIR = (State.GIMode == EGIBlendMode::ReSTIRGI);
        const bool bSuppressDiffuseIBL = State.bUseComposite && (State.GIMode != EGIBlendMode::Off);
        const bool bUseClustered = (Ctx.ImplTypeName != "StandardDeferredLightingPass");
        const FCascadedShadowData* ShadowPtr = State.bHasShadow ? &State.ShadowData : nullptr;

        State.DirectHDR = bUseClustered
            ? ClusteredDeferredPass.AddToRDG(Ctx.Builder, State.GBuffer, Ctx.Scene, Ctx.View, ShadowPtr, bSuppressDiffuseIBL, Ctx.FrameIndex)
            : StdDeferredPass.AddToRDG(Ctx.Builder, State.GBuffer, Ctx.Scene, Ctx.View, ShadowPtr, bSuppressDiffuseIBL);
        State.FinalHDR = State.DirectHDR;

        Ctx.Blackboard.SetTexture("SceneColorHDR", State.DirectHDR);
        Ctx.Blackboard.PublishPin("SceneColorHDR", State.DirectHDR, static_cast<uint32>(EPinInspectMode::HDRACES));
    });

    RegisterStageExecutor("GlobalIllumination", [this](FRenderStageBuildContext& Ctx)
    {
        auto& State = Ctx.Blackboard.GetOrCreate<FFramePipelineState>();
        const uint32 W = static_cast<uint32>(std::max(1, Ctx.View.ViewportSize.X));
        const uint32 H = static_cast<uint32>(std::max(1, Ctx.View.ViewportSize.Y));
        const FCascadedShadowData* ShadowPtr = State.bHasShadow ? &State.ShadowData : nullptr;

        if (State.bUseComposite)
        {
            Ctx.ViewportState.EnsureCompositeHistory(W, H);
            const uint32 PrevIdx = Ctx.ViewportState.CompositeHistoryIdx;
            const uint32 CurrIdx = 1u - Ctx.ViewportState.CompositeHistoryIdx;
            if ((State.bUseSSGI || State.bUseReSTIR) && Ctx.ViewportState.bCompositeHistoryValid[PrevIdx] && PrevIdx != CurrIdx && Ctx.ViewportState.CompositeHistory[PrevIdx])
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
        }

        SSGIPass.MaxBounces = GIMaxBounces;
        ReSTIRGIPass.MaxBounces = GIMaxBounces;
        DDGIPass.MaxBounces = GIMaxBounces;

        if (State.bUseSSGI)
        {
            FRDGTextureHandle SSGIFeedback = (GIMaxBounces <= 1u) ? State.DirectHDR : State.PrevCompositeHDR;
            State.SSGIHandle = SSGIPass.AddToRDG(Ctx.Builder, State.GBuffer, State.HiZHandle, SSGIFeedback, Ctx.View, Ctx.FrameIndex, /*bRunInternalDenoise=*/false);
        }
        else if (State.bUseReSTIR)
        {
            State.SSGIHandle = ReSTIRGIPass.AddToRDG(Ctx.Builder, State.GBuffer, State.HiZHandle, State.PrevCompositeHDR, Ctx.View, Ctx.FrameIndex, /*bRunInternalDenoise=*/false, &Ctx.Scene, ShadowPtr, &Ctx.GPUScene);
        }

        if (State.bUseDDGI)
        {
            State.DDGIHandle = DDGIPass.AddToRDG(Ctx.Builder, State.GBuffer, Ctx.Scene, Ctx.View, ShadowPtr, Ctx.Scene.SceneBounds, &State.DDGIAtlasHandle, Ctx.FrameIndex, &Ctx.GPUScene);
            Ctx.Blackboard.SetTexture("DDGIIrradiance", State.DDGIHandle);
            Ctx.Blackboard.PublishPin("DDGIIrradiance", State.DDGIHandle, static_cast<uint32>(EPinInspectMode::HDRACES));
            if (State.DDGIAtlasHandle.IsValid())
            {
                Ctx.Blackboard.SetTexture("DDGIAtlas", State.DDGIAtlasHandle);
                Ctx.Blackboard.PublishPin("DDGIAtlas", State.DDGIAtlasHandle, static_cast<uint32>(EPinInspectMode::HDRACES));
            }
        }
    });

    RegisterStageExecutor("GIDenoiser", [this](FRenderStageBuildContext& Ctx)
    {
        auto& State = Ctx.Blackboard.GetOrCreate<FFramePipelineState>();
        if (State.SSGIHandle.IsValid())
        {
            if (Ctx.ImplTypeName == "SVGFDenoiserPass")
            {
                State.SSGIHandle = SVGFDenoiserPass.AddToRDG(Ctx.Builder, State.GBuffer, State.SSGIHandle, Ctx.View, Ctx.FrameIndex);
            }
            else if (Ctx.ImplTypeName == "ReLAXDenoiserPass")
            {
                State.SSGIHandle = ReLAXDenoiserPass.AddToRDG(Ctx.Builder, State.GBuffer, State.SSGIHandle, Ctx.View, Ctx.FrameIndex);
            }
            else if (Ctx.ImplTypeName == "BilateralDenoiserPass")
            {
                State.SSGIHandle = BilateralDenoiserPass.AddToRDG(Ctx.Builder, State.GBuffer, State.SSGIHandle, Ctx.View, Ctx.FrameIndex);
            }
            else if (Ctx.ImplTypeName == "DLRRDenoiserPass")
            {
                FRDGTextureHandle DLRROut = DLRRPass.AddToRDG(Ctx.Builder, State.SSGIHandle, State.GBuffer, Ctx.View);
                if (DLRROut.IsValid())
                {
                    State.SSGIHandle = DLRROut;
                }
                else
                {
                    // Automatic fallback when NGX SDK or RTX hardware is unavailable
                    State.SSGIHandle = SVGFDenoiserPass.AddToRDG(Ctx.Builder, State.GBuffer, State.SSGIHandle, Ctx.View, Ctx.FrameIndex);
                }
            }
            Ctx.Blackboard.SetTexture("SSGIIrradiance", State.SSGIHandle);
            Ctx.Blackboard.PublishPin("SSGIIrradiance", State.SSGIHandle, static_cast<uint32>(EPinInspectMode::HDRACES));
        }

        const FRDGTextureHandle CombinedGI = State.SSGIHandle.IsValid() ? State.SSGIHandle : State.DDGIHandle;
        if (CombinedGI.IsValid())
        {
            Ctx.Blackboard.PublishPin("GIIrradiance", CombinedGI, static_cast<uint32>(EPinInspectMode::HDRACES));
        }
    });

    RegisterStageExecutor("LightingComposite", [this](FRenderStageBuildContext& Ctx)
    {
        auto& State = Ctx.Blackboard.GetOrCreate<FFramePipelineState>();
        if (State.bUseComposite && State.CurrCompositeHDR.IsValid())
        {
            const float SkyIBLScale = (Ctx.Scene.DirectionalLight.Intensity > 1e-4f)
                ? std::min(Ctx.Scene.DirectionalLight.Intensity / 2.0f, 1.0f)
                : 0.0f;
            LightingCompositePass.AddToRDG(Ctx.Builder, State.GBuffer, State.DirectHDR, State.SSGIHandle, State.DDGIHandle, State.CurrCompositeHDR, Ctx.View, State.GIMode, GIIntensity, SkyIBLScale, State.PrevCompositeHDR, &Ctx.Scene);
            State.FinalHDR = State.CurrCompositeHDR;
        }
        Ctx.Blackboard.SetTexture("CompositeHDR", State.FinalHDR);
        Ctx.Blackboard.PublishPin("CompositeHDR", State.FinalHDR, static_cast<uint32>(EPinInspectMode::HDRACES));
    });

    RegisterStageExecutor("SkyAndCloud", [this](FRenderStageBuildContext& Ctx)
    {
        auto& State = Ctx.Blackboard.GetOrCreate<FFramePipelineState>();
        if (Ctx.ImplTypeName == "SkyAndCloudPass")
        {
            FRDGTextureHandle SkyCloudHDR = SkyAndCloudPass.AddToRDG(Ctx.Builder, State.FinalHDR, State.GBuffer.SceneDepth, Ctx.Scene, Ctx.View, Ctx.FrameIndex);
            State.FinalHDR = SkyCloudHDR;
            Ctx.Blackboard.SetTexture("SkyAndCloudHDR", SkyCloudHDR);
            Ctx.Blackboard.PublishPin("SkyAndCloudHDR", SkyCloudHDR, static_cast<uint32>(EPinInspectMode::HDRACES));
        }
    });

    RegisterStageExecutor("Translucency", [this](FRenderStageBuildContext& Ctx)
    {
        auto& State = Ctx.Blackboard.GetOrCreate<FFramePipelineState>();
        if (Ctx.ImplTypeName == "TranslucencyPass")
        {
            TranslucencyPass.AddToRDG(Ctx.Builder, State.FinalHDR, State.GBuffer.SceneDepth, Ctx.Scene, Ctx.View, Ctx.FrameIndex);
        }
        Ctx.Blackboard.PublishPin("TranslucentHDR", State.FinalHDR, static_cast<uint32>(EPinInspectMode::HDRACES));
    });

    RegisterStageExecutor("ParticleAndBillboard", [this](FRenderStageBuildContext& Ctx)
    {
        auto& State = Ctx.Blackboard.GetOrCreate<FFramePipelineState>();
        if (Ctx.ImplTypeName == "ParticleAndBillboardPass")
        {
            ParticleAndBillboardPass.AddToRDG(Ctx.Builder, State.FinalHDR, State.GBuffer.SceneDepth, Ctx.Scene, Ctx.View, Ctx.FrameIndex);
        }
        Ctx.Blackboard.PublishPin("ParticleHDR", State.FinalHDR, static_cast<uint32>(EPinInspectMode::HDRACES));
    });

    RegisterStageExecutor("TemporalAA", [this](FRenderStageBuildContext& Ctx)
    {
        auto& State = Ctx.Blackboard.GetOrCreate<FFramePipelineState>();
        if (Ctx.ImplTypeName == "DLSSPass")
        {
            FRDGTextureHandle DLSSHDR = DLSSPass.AddToRDG(Ctx.Builder, State.FinalHDR, State.GBuffer, Ctx.View);
            if (!DLSSHDR.IsValid())
            {
                // Automatic fallback to TAAPass when NGX SDK or RTX hardware is unavailable
                DLSSHDR = TAAPass.AddToRDG(Ctx.Builder, State.FinalHDR, State.GBuffer, Ctx.View, Ctx.FrameIndex);
            }
            State.FinalHDR = DLSSHDR;
            Ctx.Blackboard.SetTexture("TemporalAAHDR", DLSSHDR);
        }
        else if (Ctx.ImplTypeName == "TAAPass")
        {
            // Bypass TAAPass automatically if hardware DLRR is actively handling reconstruction
            if (!DLRRPass.IsHardwareActive() || GraphAsset.GetStageImpl("GIDenoiser") != "DLRRDenoiserPass")
            {
                FRDGTextureHandle TAAHDR = TAAPass.AddToRDG(Ctx.Builder, State.FinalHDR, State.GBuffer, Ctx.View, Ctx.FrameIndex);
                State.FinalHDR = TAAHDR;
                Ctx.Blackboard.SetTexture("TemporalAAHDR", TAAHDR);
            }
        }
        Ctx.Blackboard.PublishPin("TemporalAAHDR", State.FinalHDR, static_cast<uint32>(EPinInspectMode::HDRACES));
    });

    RegisterStageExecutor("RayTracingCore", [this](FRenderStageBuildContext& Ctx)
    {
        if (GDynamicRHI)
        {
            Ctx.GPUScene.AddDynamicSyncToRDG(Ctx.Builder, *GDynamicRHI, Ctx.Scene, SkeletalSkinningPass.GetRTInputs(), Ctx.FrameIndex);
        }
        auto& State = Ctx.Blackboard.GetOrCreate<FFramePipelineState>();
        const bool bDirectOnly = (Ctx.ImplTypeName == "DirectRayTracingPass");
        const bool bEnableDecals = (Ctx.GetStageImpl("DeferredDecal", "DeferredDecalPass") == "DeferredDecalPass");
        State.PathTracingHDR = UnbiasedPathTracerPass.AddToRDG(
            Ctx.Builder, Ctx.Scene, Ctx.GPUScene, Ctx.View, Ctx.FrameIndex,
            bDirectOnly, &State.GBuffer.SceneDepth, bEnableDecals);
        State.FinalHDR = State.PathTracingHDR;
        Ctx.Blackboard.SetTexture("PathTracingHDR", State.PathTracingHDR);
        Ctx.Blackboard.PublishPin("PathTracingHDR", State.PathTracingHDR, static_cast<uint32>(EPinInspectMode::HDRACES));
        if (State.GBuffer.SceneDepth.IsValid())
        {
            Ctx.Blackboard.SetTexture("SceneDepth", State.GBuffer.SceneDepth);
            Ctx.Blackboard.PublishPin("SceneDepth", State.GBuffer.SceneDepth, static_cast<uint32>(EPinInspectMode::SceneDepth));
        }
    });

    RegisterStageExecutor("RayTracingAccumulation", [this](FRenderStageBuildContext& Ctx)
    {
        auto& State = Ctx.Blackboard.GetOrCreate<FFramePipelineState>();
        if (Ctx.ImplTypeName == "ProgressiveAccumulationPass" && State.PathTracingHDR.IsValid())
        {
            // Lightweight state hash covering lights, instance count, and PT parameters
            uint64 Hash = 1469598103934665603ull;
            auto Mix = [&](uint64 V) { Hash ^= V; Hash *= 1099511628211ull; };
            const FString CoreImpl = Ctx.GetStageImpl("RayTracingCore", "UnbiasedPathTracerPass");
            Mix(CoreImpl == "DirectRayTracingPass" ? 1ull : 2ull);
            Mix(UnbiasedPathTracerPass.SamplesPerPixel);
            Mix(UnbiasedPathTracerPass.MaxBounces);
            Mix(UnbiasedPathTracerPass.RRStartBounce);
            Mix(UnbiasedPathTracerPass.EmissiveRISCandidates);
            Mix(UnbiasedPathTracerPass.bEnableEmissiveNEE ? 1ull : 0ull);
            Mix(Ctx.Scene.DirectionalLight.bEnabled ? 1ull : 0ull);
            Mix(static_cast<uint64>(Ctx.Scene.DirectionalLight.Intensity * 1000.0f));
            Mix(static_cast<uint64>(Ctx.Scene.PointLights.size()));
            Mix(static_cast<uint64>(Ctx.Scene.Primitives.size()));
            Mix(Ctx.GetStageImpl("DeferredDecal", "DeferredDecalPass") == "DeferredDecalPass" ? 1ull : 0ull);
            Mix(static_cast<uint64>(Ctx.Scene.Decals.size()));
            State.FinalHDR = ProgressiveAccumPass.AddToRDG(Ctx.Builder, State.PathTracingHDR, Ctx.View, Hash);
        }
        Ctx.Blackboard.SetTexture("AccumulatedHDR", State.FinalHDR);
        Ctx.Blackboard.PublishPin("AccumulatedHDR", State.FinalHDR, static_cast<uint32>(EPinInspectMode::HDRACES));
    });
}

void FRenderPipeline::ResetDefaultGraph()
{
    GraphAsset.GraphVersion = 1;
    GraphAsset.Name = "Default";
    GraphAsset.SetPipelineMode(ERenderPipelineMode::Rasterization);
    GraphAsset.ResetStages({
        { "SkeletalSkinning",       { "SkeletalSkinningPass",           40.0f,  230.0f } },
        { "Visibility",             { "GPUDrivenVisibilityPass",       290.0f, 200.0f } },
        { "DeferredDecal",          { "DeferredDecalPass",            560.0f, 220.0f } },
        { "Shadow",                 { "CascadedShadowPass",            560.0f,  60.0f } },
        { "DeferredLighting",       { "ClusteredDeferredLightingPass", 830.0f, 130.0f } },
        { "GlobalIllumination",     { "ReSTIRGIPass",                  830.0f, 340.0f } },
        { "GIDenoiser",             { "SVGFDenoiserPass",             1100.0f, 340.0f } },
        { "LightingComposite",      { "LightingCompositePass",        1370.0f, 190.0f } },
        { "SkyAndCloud",            { "SkyAndCloudPass",              1620.0f, 140.0f } },
        { "Translucency",           { "TranslucencyPass",             1620.0f, 290.0f } },
        { "ParticleAndBillboard",   { "ParticleAndBillboardPass",     1620.0f, 440.0f } },
        { "TemporalAA",             { "TAAPass",                      1880.0f, 200.0f } },
        { "RayTracingCore",         { "UnbiasedPathTracerPass",       340.0f, 200.0f } },
        { "RayTracingAccumulation", { "ProgressiveAccumulationPass",  660.0f, 200.0f } },
        { "PostProcess",            { "ToneMappingPass",              2140.0f, 200.0f } }
    });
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

    // Use the immutable per-frame stage snapshot passed from GameThread (never race on GraphAsset)
    const ERenderPipelineMode ActiveMode = bUseAssetMode ? GraphAsset.GetPipelineMode() : InPipelineMode;
    const TMap<FString, FString> LocalSnapshot = InStageImplsSnapshot ? TMap<FString, FString>{} : GraphAsset.SnapshotStageImpls();
    const TMap<FString, FString>& StageImpls = InStageImplsSnapshot ? *InStageImplsSnapshot : LocalSnapshot;
    FRenderViewportState& VPState = ViewportStates[ViewportId];
    FRDGBlackboard Blackboard;
    auto& State = Blackboard.GetOrCreate<FFramePipelineState>();

    // Execute every registered stage slot in the ACTIVE pipeline domain strictly in order
    const auto& Slots = FRenderStageRegistry::Get().GetAllStageSlots();
    for (const auto& Slot : Slots)
    {
        if (Slot.StageId == "PostProcess" || !IsStageActiveInMode(Slot.Domain, ActiveMode))
        {
            continue;
        }
        auto ItExec = StageExecutors.find(Slot.StageId);
        if (ItExec == StageExecutors.end() || !ItExec->second)
        {
            continue;
        }
        auto ItImpl = StageImpls.find(Slot.StageId);
        const FString ImplName = (ItImpl != StageImpls.end() && !ItImpl->second.empty())
            ? ItImpl->second
            : Slot.DefaultPassTypeName;

        FRenderStageBuildContext Ctx{
            Builder,
            Blackboard,
            Scene,
            GPUScene,
            View,
            VPState,
            StageImpls,
            Slot.StageId,
            ImplName,
            FrameIndex
        };
        ItExec->second(Ctx);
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
            PinInspectPass.AddToRDG(Builder, Pin->Texture, OutputTarget, View, EffectiveMode, ToneMapPass.Exposure);
            return;
        }
    }

    // Final PostProcess stage
    auto ItPP = StageImpls.find("PostProcess");
    const FString PPImpl = (ItPP != StageImpls.end() && !ItPP->second.empty()) ? ItPP->second : "ToneMappingPass";
    if (PPImpl == "ToneMappingPass")
    {
        ToneMapPass.AddToRDG(Builder, State.FinalHDR, OutputTarget, View);
    }
    else
    {
        PinInspectPass.AddToRDG(Builder, State.FinalHDR, OutputTarget, View, EPinInspectMode::RawPassthrough, ToneMapPass.Exposure);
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

TArray<FString> FRenderPipeline::GetPublishedPinNames() const
{
    std::lock_guard<std::mutex> Lock(DebugSnapshotMutex);
    return LatestPublishedPinNames;
}

TArray<FStageRuntimeStats> FRenderPipeline::GatherStageStats(const FDynamicRHI& RHI, const FIntPoint& ViewportSize) const
{
    TArray<FStageRuntimeStats> Out;
    const ERenderPipelineMode ActiveMode = GraphAsset.GetPipelineMode();
    for (const auto& Slot : FRenderStageRegistry::Get().GetAllStageSlots())
    {
        if (!IsStageActiveInMode(Slot.Domain, ActiveMode))
        {
            continue;
        }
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

        if (!S.bIsNull)
        {
            auto ItTs = PassTimestampNames.find(S.ImplTypeName);
            if (ItTs != PassTimestampNames.end())
            {
                float TotalMs = 0.0f;
                for (const auto& Name : ItTs->second)
                {
                    float PassMs = 0.0f;
                    if (RHI.TryGetPassGpuTimeMs(Name, PassMs))
                    {
                        S.SubPassTimings.push_back({ Name, PassMs });
                        TotalMs += PassMs;
                    }
                }
                S.GpuTimeMs = TotalMs;
            }
        }
        Out.push_back(std::move(S));
    }
    return Out;
}
