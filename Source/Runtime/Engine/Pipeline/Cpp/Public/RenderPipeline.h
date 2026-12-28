#pragma once

#include "RenderPass.h"
#include "GPUScene.h"
#include "SkeletalSkinningPass.h"
#include "VegetationPass.h"
#include "ForwardVisibilityPass.h"
#include "GPUDrivenVisibilityPass.h"
#include "DeferredDecalPass.h"
#include "CascadedShadowPass.h"
#include "StandardDeferredLightingPass.h"
#include "ClusteredDeferredLightingPass.h"
#include "ToneMappingPass.h"
#include "PinInspectPass.h"
#include "SSGIPass.h"
#include "DDGIPass.h"
#include "HybridGIPass.h"
#include "ReSTIRGIPass.h"
#include "SVGFDenoiserPass.h"
#include "ReLAXDenoiserPass.h"
#include "BilateralDenoiserPass.h"
#include "LightingCompositePass.h"
#include "SkyAndCloudPass.h"
#include "TranslucencyPass.h"
#include "ParticleAndBillboardPass.h"
#include "TAAPass.h"

struct FStageRuntimeStats
{
    FString StageId;
    FString ImplTypeName;
    FText DisplayName;
    float GpuTimeMs = 0.0f;
    FPassMemoryFootprint Footprint;
    bool bIsNull = true;
};

class FRenderPipeline
{
public:
    bool Initialize(class FDynamicRHI& RHI, EPixelFormat FinalOutputFormat);
    void Shutdown();

    bool LoadGraphAsset(const FString& FilePath);
    bool SaveGraphAsset(const FString& FilePath) const;
    void ResetDefaultGraph();

    FRenderGraphAsset& GetGraphAsset() { return GraphAsset; }
    const FRenderGraphAsset& GetGraphAsset() const { return GraphAsset; }

    const FRenderPass* GetActivePass(const FString& StageId) const;
    const FRenderPass* GetPassByTypeName(const FString& StageId, const FString& TypeName) const;

    void SetExposure(float InExposure) { ToneMapPass.Exposure = InExposure; }
    float GetExposure() const { return ToneMapPass.Exposure; }
    void SetGIIntensity(float InIntensity) { GIIntensity = std::clamp(InIntensity, 0.0f, 3.0f); }
    float GetGIIntensity() const { return GIIntensity; }
    void ResetHistoryResources();

    void BuildFrame(
        FRDGBuilder& Builder,
        const FScene& Scene,
        FGPUScene& GPUScene,
        const FSceneView& View,
        FRDGTextureHandle OutputTarget,
        EPinInspectMode InspectMode = EPinInspectMode::RawPassthrough,
        const FString& InspectPinName = "",
        uint64 FrameIndex = 0);

    TArray<FStageRuntimeStats> GatherStageStats(const class FDynamicRHI& RHI, const FIntPoint& ViewportSize) const;

    FSkeletalSkinningPass SkeletalSkinningPass;
    FVegetationPass VegetationPass;
    FForwardVisibilityPass ForwardVisPass;
    FGPUDrivenVisibilityPass GPUDrivenVisPass;
    FDeferredDecalPass DeferredDecalPass;
    FCascadedShadowPass CascadedShadowPass;
    FStandardDeferredLightingPass StdDeferredPass;
    FClusteredDeferredLightingPass ClusteredDeferredPass;
    FSSGIPass SSGIPass;
    FDDGIPass DDGIPass;
    FHybridGIPass HybridGIPass;
    FReSTIRGIPass ReSTIRGIPass;
    FSVGFDenoiserPass SVGFDenoiserPass;
    FReLAXDenoiserPass ReLAXDenoiserPass;
    FBilateralDenoiserPass BilateralDenoiserPass;
    FLightingCompositePass LightingCompositePass;
    FSkyAndCloudPass SkyAndCloudPass;
    FTranslucencyPass TranslucencyPass;
    FParticleAndBillboardPass ParticleAndBillboardPass;
    FTAAPass TAAPass;
    FToneMappingPass ToneMapPass;
    FPinInspectPass PinInspectPass;

    float GIIntensity = 1.0f;

private:
    void RegisterAllStages();
    void EnsureCompositeHistory(uint32 W, uint32 H);

    FRHITextureRef CompositeHistory[2];
    bool bCompositeHistoryValid[2]{ false, false };
    uint32 CompositeHistoryIdx = 0;
    FIntPoint CachedCompositeSize{ 0, 0 };

    FRenderGraphAsset GraphAsset;
    TMap<FString, TUniquePtr<FNullRenderPass>> NullPasses;
    bool bInitialized = false;
};
