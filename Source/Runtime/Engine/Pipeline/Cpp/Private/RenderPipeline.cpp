#include "RenderPipeline.h"
#include "DynamicRHI.h"
#include "Misc/Paths.h"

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
        !LightingCompositePass.Initialize(RHI) ||
        !SkyAndCloudPass.Initialize(RHI) ||
        !TranslucencyPass.Initialize(RHI) ||
        !ParticleAndBillboardPass.Initialize(RHI) ||
        !TAAPass.Initialize(RHI) ||
        !ToneMapPass.Initialize(RHI, FinalOutputFormat) ||
        !PinInspectPass.Initialize(RHI, FinalOutputFormat))
    {
        UNICORN_LOG(LogRDG, Error, "FRenderPipeline 渲染 Pass 初始化失败");
        Shutdown();
        return false;
    }

    HybridGIPass.BindSubPasses(&SSGIPass, &DDGIPass);
    RegisterAllStages();
    const FString DefaultGraphPath = FPaths::ContentDir() + "/Engine/RenderGraphs/Default.ugraph";
    if (!GraphAsset.LoadFromFile(DefaultGraphPath))
    {
        ResetDefaultGraph();
    }
    else if (GraphAsset.Stages.find("TemporalAA") == GraphAsset.Stages.end())
    {
        GraphAsset.SetStageImpl("TemporalAA", "TAAPass");
        GraphAsset.Stages["TemporalAA"].PosX = 1880.0f;
        GraphAsset.Stages["TemporalAA"].PosY = 200.0f;
        auto ItPP = GraphAsset.Stages.find("PostProcess");
        if (ItPP != GraphAsset.Stages.end() && ItPP->second.PosX < 2100.0f)
        {
            ItPP->second.PosX = 2140.0f;
        }
    }

    bInitialized = true;
    return true;
}

void FRenderPipeline::ResetHistoryResources()
{
    SSGIPass.ResetHistoryResources();
    ReSTIRGIPass.ResetHistoryResources();
    SVGFDenoiserPass.ResetHistoryResources();
    ReLAXDenoiserPass.ResetHistoryResources();
    TAAPass.ResetHistoryResources();
    for (uint32 i = 0; i < 2; ++i)
    {
        CompositeHistory[i].reset();
        bCompositeHistoryValid[i] = false;
    }
    CompositeHistoryIdx = 0;
    CachedCompositeSize = { 0, 0 };
}

void FRenderPipeline::EnsureCompositeHistory(uint32 W, uint32 H)
{
    if (CompositeHistory[0] && CompositeHistory[1] &&
        CachedCompositeSize.X == static_cast<int32>(W) &&
        CachedCompositeSize.Y == static_cast<int32>(H))
    {
        return;
    }
    for (uint32 i = 0; i < 2; ++i)
    {
        CompositeHistory[i].reset();
        bCompositeHistoryValid[i] = false;
    }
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

void FRenderPipeline::Shutdown()
{
    ResetHistoryResources();
    PinInspectPass.Shutdown();
    ToneMapPass.Shutdown();
    TAAPass.Shutdown();
    ParticleAndBillboardPass.Shutdown();
    TranslucencyPass.Shutdown();
    SkyAndCloudPass.Shutdown();
    LightingCompositePass.Shutdown();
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
    bInitialized = false;
}

void FRenderPipeline::RegisterAllStages()
{
    auto& Reg = FRenderStageRegistry::Get();
    Reg.Clear();
    NullPasses.clear();

    auto AddStage = [&](const FString& Id, FText Name, bool bAllowNull, const FString& DefaultImpl, TArray<FString> Impls)
    {
        FRenderStageSlot Slot;
        Slot.StageId = Id;
        Slot.DisplayName = Name;
        Slot.bAllowNullImplementation = bAllowNull;
        Slot.DefaultPassTypeName = DefaultImpl;
        Slot.AvailablePassTypeNames = std::move(Impls);
        Reg.RegisterStageSlot(Slot);
        NullPasses.emplace(Id, std::make_unique<FNullRenderPass>(Id));
    };

    AddStage("SkeletalSkinning",     LOCTEXT("Stage_Skinning", "骨骼蒙皮阶段"),           true,  "SkeletalSkinningPass",         { "SkeletalSkinningPass" });
    AddStage("Visibility",           LOCTEXT("Stage_Visibility", "可见性阶段"),           false, "GPUDrivenVisibilityPass",      { "GPUDrivenVisibilityPass", "ForwardVisibilityPass" });
    AddStage("DeferredDecal",        LOCTEXT("Stage_Decal", "延迟贴花阶段"),              true,  "DeferredDecalPass",            { "DeferredDecalPass" });
    AddStage("Shadow",               LOCTEXT("Stage_Shadow", "阴影阶段"),                 true,  "CascadedShadowPass",           { "CascadedShadowPass" });
    AddStage("DeferredLighting",     LOCTEXT("Stage_DeferredLighting", "延迟光照阶段"),   false, "ClusteredDeferredLightingPass",{ "ClusteredDeferredLightingPass", "StandardDeferredLightingPass" });
    AddStage("GlobalIllumination",   LOCTEXT("Stage_GlobalIllumination", "全局光照阶段"), true,  "HybridGIPass",                  { "HybridGIPass", "SSGIPass", "DDGIPass", "ReSTIRGIPass" });
    AddStage("GIDenoiser",           LOCTEXT("Stage_GIDenoiser", "GI 降噪阶段"),          true,  "SVGFDenoiserPass",              { "SVGFDenoiserPass", "ReLAXDenoiserPass", "BilateralDenoiserPass" });
    AddStage("LightingComposite",    LOCTEXT("Stage_Composite", "光照合成阶段"),          true,  "LightingCompositePass",         { "LightingCompositePass" });
    AddStage("SkyAndCloud",          LOCTEXT("Stage_SkyCloud", "大气与体积云阶段"),       true,  "SkyAndCloudPass",              { "SkyAndCloudPass" });
    AddStage("Translucency",         LOCTEXT("Stage_Translucency", "半透明阶段"),         true,  "TranslucencyPass",             { "TranslucencyPass" });
    AddStage("ParticleAndBillboard", LOCTEXT("Stage_Particle", "粒子与公告牌阶段"),       true,  "ParticleAndBillboardPass",     { "ParticleAndBillboardPass" });
    AddStage("TemporalAA",           LOCTEXT("Stage_TemporalAA", "时域抗锯齿阶段"),       true,  "TAAPass",                      { "TAAPass" });
    AddStage("PostProcess",          LOCTEXT("Stage_PostProcess", "后处理链阶段"),        true,  "ToneMappingPass",              { "ToneMappingPass" });
}

void FRenderPipeline::ResetDefaultGraph()
{
    GraphAsset.GraphVersion = 1;
    GraphAsset.Name = "Default";
    GraphAsset.ResetStages({
        { "SkeletalSkinning",     { "SkeletalSkinningPass",           40.0f,  230.0f } },
        { "Visibility",           { "GPUDrivenVisibilityPass",       290.0f, 200.0f } },
        { "DeferredDecal",        { "DeferredDecalPass",            560.0f, 220.0f } },
        { "Shadow",               { "CascadedShadowPass",            560.0f,  60.0f } },
        { "DeferredLighting",     { "ClusteredDeferredLightingPass", 830.0f, 130.0f } },
        { "GlobalIllumination",   { "HybridGIPass",                  830.0f, 340.0f } },
        { "GIDenoiser",           { "SVGFDenoiserPass",             1100.0f, 340.0f } },
        { "LightingComposite",    { "LightingCompositePass",        1370.0f, 190.0f } },
        { "SkyAndCloud",          { "SkyAndCloudPass",              1620.0f, 140.0f } },
        { "Translucency",         { "TranslucencyPass",             1620.0f, 290.0f } },
        { "ParticleAndBillboard", { "ParticleAndBillboardPass",     1620.0f, 440.0f } },
        { "TemporalAA",           { "TAAPass",                      1880.0f, 200.0f } },
        { "PostProcess",          { "ToneMappingPass",              2140.0f, 200.0f } }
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
    if (TypeName == "SkeletalSkinningPass")          return &SkeletalSkinningPass;
    if (TypeName == "ForwardVisibilityPass")         return &ForwardVisPass;
    if (TypeName == "GPUDrivenVisibilityPass")       return &GPUDrivenVisPass;
    if (TypeName == "DeferredDecalPass")             return &DeferredDecalPass;
    if (TypeName == "CascadedShadowPass")            return &CascadedShadowPass;
    if (TypeName == "StandardDeferredLightingPass")  return &StdDeferredPass;
    if (TypeName == "ClusteredDeferredLightingPass") return &ClusteredDeferredPass;
    if (TypeName == "SSGIPass")                      return &SSGIPass;
    if (TypeName == "DDGIPass")                      return &DDGIPass;
    if (TypeName == "HybridGIPass")                  return &HybridGIPass;
    if (TypeName == "ReSTIRGIPass")                  return &ReSTIRGIPass;
    if (TypeName == "SVGFDenoiserPass")              return &SVGFDenoiserPass;
    if (TypeName == "ReLAXDenoiserPass")             return &ReLAXDenoiserPass;
    if (TypeName == "BilateralDenoiserPass")         return &BilateralDenoiserPass;
    if (TypeName == "LightingCompositePass")         return &LightingCompositePass;
    if (TypeName == "SkyAndCloudPass")               return &SkyAndCloudPass;
    if (TypeName == "TranslucencyPass")              return &TranslucencyPass;
    if (TypeName == "ParticleAndBillboardPass")      return &ParticleAndBillboardPass;
    if (TypeName == "TAAPass")                       return &TAAPass;
    if (TypeName == "ToneMappingPass")               return &ToneMapPass;

    const auto It = NullPasses.find(StageId);
    return (It != NullPasses.end()) ? It->second.get() : nullptr;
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
    uint64 FrameIndex)
{
    if (!bInitialized)
    {
        return;
    }

    // Take a single immutable snapshot of stage implementations for this entire frame
    const TMap<FString, FString> StageImpls = GraphAsset.SnapshotStageImpls();
    auto GetSnapImpl = [&](const FString& StageId, const FString& Fallback) -> FString
    {
        auto It = StageImpls.find(StageId);
        return (It != StageImpls.end() && !It->second.empty()) ? It->second : Fallback;
    };

    const FString SkinImpl    = GetSnapImpl("SkeletalSkinning", "SkeletalSkinningPass");
    const FString VisImpl     = GetSnapImpl("Visibility", "GPUDrivenVisibilityPass");
    const FString DecalImpl   = GetSnapImpl("DeferredDecal", "DeferredDecalPass");
    const FString ShdImpl     = GetSnapImpl("Shadow", "CascadedShadowPass");
    const FString LitImpl     = GetSnapImpl("DeferredLighting", "ClusteredDeferredLightingPass");
    const FString GIImpl      = GetSnapImpl("GlobalIllumination", "HybridGIPass");
    const FString DenoiseImpl = GetSnapImpl("GIDenoiser", "SVGFDenoiserPass");
    const FString CompImpl    = GetSnapImpl("LightingComposite", "LightingCompositePass");
    const FString SkyImpl     = GetSnapImpl("SkyAndCloud", "SkyAndCloudPass");
    const FString TransImpl   = GetSnapImpl("Translucency", "TranslucencyPass");
    const FString PartImpl    = GetSnapImpl("ParticleAndBillboard", "ParticleAndBillboardPass");
    const FString TAAImpl     = GetSnapImpl("TemporalAA", "TAAPass");
    const FString PPImpl      = GetSnapImpl("PostProcess", "ToneMappingPass");

    const bool bUseSkinning    = (SkinImpl == "SkeletalSkinningPass");
    const bool bUseGPUDriven   = (VisImpl != "ForwardVisibilityPass") && GPUScene.IsValid();
    const bool bUseDecal       = (DecalImpl == "DeferredDecalPass");
    const bool bUseShadow      = (ShdImpl == "CascadedShadowPass");
    const bool bUseClustered   = (LitImpl != "StandardDeferredLightingPass");
    const bool bUseComposite   = (CompImpl == "LightingCompositePass");
    const bool bUseSkyCloud    = (SkyImpl == "SkyAndCloudPass");
    const bool bUseTranslucency= (TransImpl == "TranslucencyPass");
    const bool bUseParticles   = (PartImpl == "ParticleAndBillboardPass");
    const bool bUseTAA         = (TAAImpl == "TAAPass");
    const bool bUseToneMap     = (PPImpl == "ToneMappingPass");

    EGIBlendMode GIMode = EGIBlendMode::Off;
    if (GIImpl == "SSGIPass")          GIMode = EGIBlendMode::SSGI;
    else if (GIImpl == "DDGIPass")     GIMode = EGIBlendMode::DDGI;
    else if (GIImpl == "HybridGIPass") GIMode = EGIBlendMode::Hybrid;
    else if (GIImpl == "ReSTIRGIPass") GIMode = EGIBlendMode::ReSTIRGI;

    const bool bUseSSGI   = (GIMode == EGIBlendMode::SSGI || GIMode == EGIBlendMode::Hybrid);
    const bool bUseDDGI   = (GIMode == EGIBlendMode::DDGI || GIMode == EGIBlendMode::Hybrid);
    const bool bUseReSTIR = (GIMode == EGIBlendMode::ReSTIRGI);
    const bool bSuppressDiffuseIBL = bUseComposite && (GIMode != EGIBlendMode::Off);

    const uint32 W = static_cast<uint32>(std::max(1, View.ViewportSize.X));
    const uint32 H = static_cast<uint32>(std::max(1, View.ViewportSize.Y));

    if (bUseSkinning)
    {
        SkeletalSkinningPass.AddSkinningComputeToRDG(Builder, Scene, View, FrameIndex);
    }

    FRDGTextureHandle HiZHandle;
    FGBufferTargets GBuffer = bUseGPUDriven
        ? GPUDrivenVisPass.AddToRDG(Builder, GPUScene, View, &HiZHandle, FrameIndex, &Scene)
        : ForwardVisPass.AddToRDG(Builder, Scene, View, FrameIndex);

    if (bUseSkinning)
    {
        SkeletalSkinningPass.AddGBufferDrawToRDG(Builder, GBuffer, Scene, View, FrameIndex);
    }
    VegetationPass.AddToRDG(Builder, GBuffer, Scene, View, FrameIndex);

    if (bUseDecal)
    {
        DeferredDecalPass.AddToRDG(Builder, GBuffer, Scene, View, FrameIndex);
    }

    FCascadedShadowData ShadowData;
    const FCascadedShadowData* ShadowPtr = nullptr;
    if (bUseShadow)
    {
        ShadowData = CascadedShadowPass.AddToRDG(Builder, Scene, View, FrameIndex);
        ShadowPtr = &ShadowData;
    }

    FRDGTextureHandle DirectHDR = bUseClustered
        ? ClusteredDeferredPass.AddToRDG(Builder, GBuffer, Scene, View, ShadowPtr, bSuppressDiffuseIBL, FrameIndex)
        : StdDeferredPass.AddToRDG(Builder, GBuffer, Scene, View, ShadowPtr, bSuppressDiffuseIBL);

    FRDGTextureHandle PrevCompositeH;
    FRDGTextureHandle CurrCompositeH;
    if (bUseComposite)
    {
        EnsureCompositeHistory(W, H);
        const uint32 PrevIdx = CompositeHistoryIdx;
        const uint32 CurrIdx = 1u - CompositeHistoryIdx;
        if (bUseSSGI && bCompositeHistoryValid[PrevIdx] && PrevIdx != CurrIdx && CompositeHistory[PrevIdx])
        {
            PrevCompositeH = Builder.RegisterExternalTexture("CompositeHDR_Prev", CompositeHistory[PrevIdx], ERHIAccess::SRVCompute);
        }
        if (CompositeHistory[CurrIdx])
        {
            CurrCompositeH = Builder.RegisterExternalTexture(
                "CompositeHDR_Curr", CompositeHistory[CurrIdx],
                bCompositeHistoryValid[CurrIdx] ? ERHIAccess::SRVCompute : ERHIAccess::Unknown);
            Builder.QueueTextureExtraction(CurrCompositeH, ERHIAccess::SRVCompute);
            bCompositeHistoryValid[CurrIdx] = true;
            CompositeHistoryIdx = CurrIdx;
        }
    }

    FRDGTextureHandle SSGIHandle;
    if (bUseSSGI)
    {
        SSGIHandle = SSGIPass.AddToRDG(Builder, GBuffer, HiZHandle, PrevCompositeH, View, FrameIndex, /*bRunInternalDenoise=*/false);
    }
    else if (bUseReSTIR)
    {
        SSGIHandle = ReSTIRGIPass.AddToRDG(Builder, GBuffer, HiZHandle, PrevCompositeH, View, FrameIndex, /*bRunInternalDenoise=*/false);
    }

    if (SSGIHandle.IsValid())
    {
        if (DenoiseImpl == "SVGFDenoiserPass")
        {
            SSGIHandle = SVGFDenoiserPass.AddToRDG(Builder, GBuffer, SSGIHandle, View, FrameIndex);
        }
        else if (DenoiseImpl == "ReLAXDenoiserPass")
        {
            SSGIHandle = ReLAXDenoiserPass.AddToRDG(Builder, GBuffer, SSGIHandle, View, FrameIndex);
        }
        else if (DenoiseImpl == "BilateralDenoiserPass")
        {
            SSGIHandle = BilateralDenoiserPass.AddToRDG(Builder, GBuffer, SSGIHandle, View, FrameIndex);
        }
    }

    FRDGTextureHandle DDGIHandle;
    FRDGTextureHandle DDGIAtlasHandle;
    if (bUseDDGI)
    {
        DDGIHandle = DDGIPass.AddToRDG(Builder, GBuffer, Scene, View, ShadowPtr, Scene.SceneBounds, &DDGIAtlasHandle, FrameIndex);
    }

    FRDGTextureHandle FinalHDR = DirectHDR;
    if (bUseComposite && CurrCompositeH.IsValid())
    {
        LightingCompositePass.AddToRDG(Builder, GBuffer, DirectHDR, SSGIHandle, DDGIHandle, CurrCompositeH, View, GIMode, GIIntensity);
        FinalHDR = CurrCompositeH;
    }

    FRDGTextureHandle SkyCloudHDR;
    if (bUseSkyCloud)
    {
        SkyCloudHDR = SkyAndCloudPass.AddToRDG(Builder, FinalHDR, GBuffer.SceneDepth, Scene, View, FrameIndex);
        FinalHDR = SkyCloudHDR;
    }

    if (bUseTranslucency)
    {
        TranslucencyPass.AddToRDG(Builder, FinalHDR, GBuffer.SceneDepth, Scene, View, FrameIndex);
    }

    if (bUseParticles)
    {
        ParticleAndBillboardPass.AddToRDG(Builder, FinalHDR, GBuffer.SceneDepth, Scene, View, FrameIndex);
    }

    FRDGTextureHandle TAAHDR;
    if (bUseTAA)
    {
        TAAHDR = TAAPass.AddToRDG(Builder, FinalHDR, GBuffer, View, FrameIndex);
        FinalHDR = TAAHDR;
    }

    // Pin inspection routing (when user clicks an output pin in the Render Graph Editor)
    if (!InspectPinName.empty())
    {
        FRDGTextureHandle Src;
        EPinInspectMode Mode = InspectMode;
        if (InspectPinName == "GBufferA" || InspectPinName == "Albedo" || InspectPinName == "Metallic")
        {
            Src = GBuffer.GBufferA;
            if (InspectPinName == "GBufferA") Mode = EPinInspectMode::Albedo;
        }
        else if (InspectPinName == "GBufferB" || InspectPinName == "Roughness")
        {
            Src = GBuffer.GBufferB;
            if (InspectPinName == "GBufferB") Mode = EPinInspectMode::WorldNormal;
        }
        else if (InspectPinName == "SceneDepth")
        {
            Src = GBuffer.SceneDepth;
            Mode = EPinInspectMode::SceneDepth;
        }
        else if (InspectPinName == "MotionVector")
        {
            Src = GBuffer.MotionVector;
            Mode = EPinInspectMode::MotionVector;
        }
        else if (InspectPinName == "HiZPyramid" && HiZHandle.IsValid())
        {
            Src = HiZHandle;
            Mode = EPinInspectMode::HiZPyramid;
        }
        else if (InspectPinName == "ShadowAtlas" && ShadowData.ShadowAtlas.IsValid())
        {
            Src = ShadowData.ShadowAtlas;
            Mode = EPinInspectMode::ShadowAtlas;
        }
        else if (InspectPinName == "SSGIIrradiance" && SSGIHandle.IsValid())
        {
            Src = SSGIHandle;
            Mode = EPinInspectMode::HDRACES;
        }
        else if (InspectPinName == "DDGIIrradiance" && DDGIHandle.IsValid())
        {
            Src = DDGIHandle;
            Mode = EPinInspectMode::HDRACES;
        }
        else if (InspectPinName == "DDGIAtlas" && DDGIAtlasHandle.IsValid())
        {
            Src = DDGIAtlasHandle;
            Mode = EPinInspectMode::HDRACES;
        }
        else if (InspectPinName == "GIIrradiance")
        {
            Src = SSGIHandle.IsValid() ? SSGIHandle : DDGIHandle;
            Mode = EPinInspectMode::HDRACES;
        }
        else if (InspectPinName == "SceneColorHDR")
        {
            Src = DirectHDR;
            Mode = EPinInspectMode::HDRACES;
        }
        else if (InspectPinName == "CompositeHDR")
        {
            Src = CurrCompositeH.IsValid() ? CurrCompositeH : DirectHDR;
            Mode = EPinInspectMode::HDRACES;
        }
        else if (InspectPinName == "SkyAndCloudHDR" && SkyCloudHDR.IsValid())
        {
            Src = SkyCloudHDR;
            Mode = EPinInspectMode::HDRACES;
        }
        else if (InspectPinName == "TranslucentHDR" || InspectPinName == "ParticleHDR")
        {
            Src = FinalHDR;
            Mode = EPinInspectMode::HDRACES;
        }
        else if (InspectPinName == "TemporalAAHDR")
        {
            Src = TAAHDR.IsValid() ? TAAHDR : FinalHDR;
            Mode = EPinInspectMode::HDRACES;
        }

        if (Src.IsValid())
        {
            PinInspectPass.AddToRDG(Builder, Src, OutputTarget, View, Mode, ToneMapPass.Exposure);
            return;
        }
    }

    if (bUseToneMap)
    {
        ToneMapPass.AddToRDG(Builder, FinalHDR, OutputTarget, View);
    }
    else
    {
        PinInspectPass.AddToRDG(Builder, FinalHDR, OutputTarget, View, EPinInspectMode::RawPassthrough, ToneMapPass.Exposure);
    }
}

TArray<FStageRuntimeStats> FRenderPipeline::GatherStageStats(const FDynamicRHI& RHI, const FIntPoint& ViewportSize) const
{
    TArray<FStageRuntimeStats> Out;
    for (const auto& Slot : FRenderStageRegistry::Get().GetAllStageSlots())
    {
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
            if (S.ImplTypeName == "SkeletalSkinningPass")
            {
                S.GpuTimeMs =
                    RHI.GetPassGpuTimeMs("Skeletal_ComputeSkinning") +
                    RHI.GetPassGpuTimeMs("Skeletal_GBufferDraw") +
                    RHI.GetPassGpuTimeMs("Vegetation_GBufferDraw");
            }
            else if (S.ImplTypeName == "ForwardVisibilityPass")
            {
                S.GpuTimeMs = RHI.GetPassGpuTimeMs("ForwardVisibilityPass");
            }
            else if (S.ImplTypeName == "GPUDrivenVisibilityPass")
            {
                S.GpuTimeMs =
                    RHI.GetPassGpuTimeMs("GPUDriven_Phase1_CullAndRaster") +
                    RHI.GetPassGpuTimeMs("GPUDriven_BuildHiZ_Phase1") +
                    RHI.GetPassGpuTimeMs("GPUDriven_Phase2_Disocclusion") +
                    RHI.GetPassGpuTimeMs("GPUDriven_BuildHiZ_Final") +
                    RHI.GetPassGpuTimeMs("GPUDriven_VisibilityResolve");
            }
            else if (S.ImplTypeName == "DeferredDecalPass")
            {
                S.GpuTimeMs = RHI.GetPassGpuTimeMs("DeferredDecalPass");
            }
            else if (S.ImplTypeName == "CascadedShadowPass")
            {
                S.GpuTimeMs = RHI.GetPassGpuTimeMs("CascadedShadowPass");
            }
            else if (S.ImplTypeName == "StandardDeferredLightingPass")
            {
                S.GpuTimeMs = RHI.GetPassGpuTimeMs("StandardDeferredLightingPass");
            }
            else if (S.ImplTypeName == "ClusteredDeferredLightingPass")
            {
                S.GpuTimeMs =
                    RHI.GetPassGpuTimeMs("Clustered_BuildAABB") +
                    RHI.GetPassGpuTimeMs("Clustered_LightCull") +
                    RHI.GetPassGpuTimeMs("Clustered_DeferredLighting");
            }
            else if (S.ImplTypeName == "SSGIPass")
            {
                S.GpuTimeMs =
                    RHI.GetPassGpuTimeMs("SSGI_RayMarch") +
                    RHI.GetPassGpuTimeMs("SSGI_TemporalFilter") +
                    RHI.GetPassGpuTimeMs("SSGI_SpatialDenoise_0") +
                    RHI.GetPassGpuTimeMs("SSGI_SpatialDenoise_1") +
                    RHI.GetPassGpuTimeMs("SSGI_SpatialDenoise_2");
            }
            else if (S.ImplTypeName == "DDGIPass")
            {
                S.GpuTimeMs =
                    RHI.GetPassGpuTimeMs("DDGI_RayTrace") +
                    RHI.GetPassGpuTimeMs("DDGI_UpdateIrradiance") +
                    RHI.GetPassGpuTimeMs("DDGI_UpdateVisibility") +
                    RHI.GetPassGpuTimeMs("DDGI_Evaluate");
            }
            else if (S.ImplTypeName == "HybridGIPass")
            {
                S.GpuTimeMs =
                    RHI.GetPassGpuTimeMs("SSGI_RayMarch") +
                    RHI.GetPassGpuTimeMs("SSGI_TemporalFilter") +
                    RHI.GetPassGpuTimeMs("SSGI_SpatialDenoise_0") +
                    RHI.GetPassGpuTimeMs("SSGI_SpatialDenoise_1") +
                    RHI.GetPassGpuTimeMs("SSGI_SpatialDenoise_2") +
                    RHI.GetPassGpuTimeMs("DDGI_RayTrace") +
                    RHI.GetPassGpuTimeMs("DDGI_UpdateIrradiance") +
                    RHI.GetPassGpuTimeMs("DDGI_UpdateVisibility") +
                    RHI.GetPassGpuTimeMs("DDGI_Evaluate");
            }
            else if (S.ImplTypeName == "ReSTIRGIPass")
            {
                S.GpuTimeMs =
                    RHI.GetPassGpuTimeMs("ReSTIRGI_InitialSample") +
                    RHI.GetPassGpuTimeMs("ReSTIRGI_TemporalReuse") +
                    RHI.GetPassGpuTimeMs("ReSTIRGI_SpatialReuse_0") +
                    RHI.GetPassGpuTimeMs("ReSTIRGI_SpatialReuse_1") +
                    RHI.GetPassGpuTimeMs("ReSTIRGI_Resolve") +
                    RHI.GetPassGpuTimeMs("ReSTIRGI_Atrous_0") +
                    RHI.GetPassGpuTimeMs("ReSTIRGI_Atrous_1") +
                    RHI.GetPassGpuTimeMs("ReSTIRGI_Atrous_2");
            }
            else if (S.ImplTypeName == "SVGFDenoiserPass")
            {
                S.GpuTimeMs =
                    RHI.GetPassGpuTimeMs("SVGF_Temporal") +
                    RHI.GetPassGpuTimeMs("SVGF_Atrous_0") +
                    RHI.GetPassGpuTimeMs("SVGF_Atrous_1") +
                    RHI.GetPassGpuTimeMs("SVGF_Atrous_2");
            }
            else if (S.ImplTypeName == "ReLAXDenoiserPass")
            {
                S.GpuTimeMs =
                    RHI.GetPassGpuTimeMs("ReLAX_Temporal") +
                    RHI.GetPassGpuTimeMs("ReLAX_Atrous_0") +
                    RHI.GetPassGpuTimeMs("ReLAX_Atrous_1") +
                    RHI.GetPassGpuTimeMs("ReLAX_Atrous_2");
            }
            else if (S.ImplTypeName == "BilateralDenoiserPass")
            {
                S.GpuTimeMs =
                    RHI.GetPassGpuTimeMs("Bilateral_Pass0") +
                    RHI.GetPassGpuTimeMs("Bilateral_Pass1");
            }
            else if (S.ImplTypeName == "LightingCompositePass")
            {
                S.GpuTimeMs = RHI.GetPassGpuTimeMs("LightingCompositePass");
            }
            else if (S.ImplTypeName == "SkyAndCloudPass")
            {
                S.GpuTimeMs = RHI.GetPassGpuTimeMs("SkyAndCloudPass");
            }
            else if (S.ImplTypeName == "TranslucencyPass")
            {
                S.GpuTimeMs = RHI.GetPassGpuTimeMs("TranslucencyPass");
            }
            else if (S.ImplTypeName == "ParticleAndBillboardPass")
            {
                S.GpuTimeMs =
                    RHI.GetPassGpuTimeMs("Particle_Simulate") +
                    RHI.GetPassGpuTimeMs("Particle_RenderBillboards") +
                    RHI.GetPassGpuTimeMs("Billboard_Render");
            }
            else if (S.ImplTypeName == "TAAPass")
            {
                S.GpuTimeMs =
                    RHI.GetPassGpuTimeMs("TAA_Resolve") +
                    RHI.GetPassGpuTimeMs("TAA_RCAS");
            }
            else if (S.ImplTypeName == "ToneMappingPass")
            {
                S.GpuTimeMs =
                    RHI.GetPassGpuTimeMs("Bloom_Extract") +
                    RHI.GetPassGpuTimeMs("Bloom_BlurH") +
                    RHI.GetPassGpuTimeMs("Bloom_BlurV") +
                    RHI.GetPassGpuTimeMs("ToneMappingPass");
            }
        }
        Out.push_back(std::move(S));
    }
    return Out;
}
