#pragma once

#include "RenderPass.h"
#include "RDGBlackboard.h"
#include "GPUScene.h"
#include "GPUSceneSyncPass.h"
#include "SkeletalSkinningPass.h"
#include "VegetationPass.h"
#include "ForwardVisibilityPass.h"
#include "GPUDrivenVisibilityPass.h"
#include "DeferredDecalPass.h"
#include "CascadedShadowPass.h"
#include "VirtualShadowMapPass.h"
#include "MegaLightsPass.h"
#include "DynamicWindPass.h"
#include "TSRPass.h"
#include "StandardDeferredLightingPass.h"
#include "ClusteredDeferredLightingPass.h"
#include "AccumulationDoFPass.h"
#include "AutoExposurePass.h"
#include "SPDBloomPass.h"
#include "ToneMappingPass.h"
#include "PinInspectPass.h"
#include "SSGIPass.h"
#include "DDGIPass.h"
#include "HybridGIPass.h"
#include "ReSTIRGIPass.h"
#include "SVGFDenoiserPass.h"
#include "ReLAXDenoiserPass.h"
#include "BilateralDenoiserPass.h"
#include "DLRRDenoiserPass.h"
#include "DLSSPass.h"
#include "SpecularReflectionPass.h"
#include "LightingCompositePass.h"
#include "SkyAndCloudPass.h"
#include "TranslucencyPass.h"
#include "ParticleAndBillboardPass.h"
#include "TAAPass.h"
#include "PathTracingPass.h"
#include "RayTracingDenoiserPass.h"

struct FSubPassGpuTiming
{
    uint32 ExecutionOrderIndex = 0;
    FString PassName;
    FString TimestampKey;
    ERDGPassExecKind ExecKind = ERDGPassExecKind::Empty;
    uint32 RenderPassCount = 0;
    uint32 DrawCalls = 0;
    uint32 Dispatches = 0;
    uint32 TransferOps = 0;
    float GpuTimeMs = 0.0f;
    uint64 TransientBytes = 0;
    uint64 PersistentBytes = 0;
    TArray<FRDGPassResourceRef> Inputs;
    TArray<FRDGPassResourceRef> Outputs;
    TArray<FRHISubOpRecord> SubOps;
};

struct FStageRuntimeStats
{
    FString StageId;
    FString ImplTypeName;
    FText DisplayName;
    float GpuTimeMs = 0.0f;
    uint64 TransientBytes = 0;
    TArray<FSubPassGpuTiming> SubPassTimings;
    FPassMemoryFootprint Footprint;
    bool bIsNull = true;
};

struct FRenderViewportState
{
    FRHITextureRef CompositeHistory[2];
    bool bCompositeHistoryValid[2]{ false, false };
    uint32 CompositeHistoryIdx = 0;
    FIntPoint CachedCompositeSize{ 0, 0 };

    void Reset();
    void EnsureCompositeHistory(uint32 W, uint32 H);
};

struct FRenderStageBuildContext
{
    FRDGBuilder& Builder;
    FRDGBlackboard& Blackboard;
    const FScene& Scene;
    FGPUScene& GPUScene;
    const FSceneView& View;
    FRenderViewportState& ViewportState;
    const TMap<FString, FString>& StageImpls;
    const TArray<FRenderGraphEdge>& GraphEdges;
    FString StageId;
    FString ImplTypeName;
    uint64 FrameIndex = 0;

    FString GetStageImpl(const FString& InStageId, const FString& Fallback) const
    {
        auto It = StageImpls.find(InStageId);
        return (It != StageImpls.end() && !It->second.empty()) ? It->second : Fallback;
    }

    FString ResolveInputKey(const FString& InputPin, const FString& FallbackKey = "") const
    {
        for (const auto& Edge : GraphEdges)
        {
            if (Edge.ToStage == StageId && Edge.ToPin == InputPin)
            {
                return FRenderGraphAsset::MakePinKey(Edge.FromStage, Edge.FromPin);
            }
        }
        return FallbackKey;
    }

    FRDGTextureHandle GetInputTexture(const FString& InputPin, const FString& FallbackKey = "") const
    {
        const FString ConnectedKey = ResolveInputKey(InputPin, "");
        if (!ConnectedKey.empty())
        {
            const FRDGTextureHandle H = Blackboard.GetTexture(ConnectedKey);
            if (H.IsValid())
            {
                return H;
            }
        }
        if (!FallbackKey.empty())
        {
            return Blackboard.GetTexture(FallbackKey);
        }
        return {};
    }

    void SetOutputTexture(const FString& OutputPin, FRDGTextureHandle Handle) const
    {
        if (Handle.IsValid())
        {
            Blackboard.SetTexture(FRenderGraphAsset::MakePinKey(StageId, OutputPin), Handle);
            Blackboard.SetTexture(OutputPin, Handle);
        }
    }
};

struct FGIFrameModeState
{
    EGIBlendMode GIMode = EGIBlendMode::Off;
    bool bUseSSGI = false;
    bool bUseDDGI = false;
    bool bUseReSTIR = false;
    bool bUseComposite = false;
};

class FRenderPipeline
{
public:
    using FStageExecuteFn = std::function<void(FRenderStageBuildContext&)>;

    bool Initialize(class FDynamicRHI& RHI, EPixelFormat FinalOutputFormat);
    void Shutdown();

    bool LoadGraphAsset(const FString& FilePath);
    bool SaveGraphAsset(const FString& FilePath) const;
    void ResetDefaultGraph();

    FRenderGraphAsset& GetGraphAsset() { return GraphAsset; }
    const FRenderGraphAsset& GetGraphAsset() const { return GraphAsset; }

    // Registry API: add new render passes or custom stages without modifying BuildFrame
    void RegisterPassInstance(const FString& TypeName, FRenderPass* Pass, TArray<FString> TimestampNames = {});
    void RegisterStageExecutor(const FString& StageId, FStageExecuteFn Executor);
    void RegisterCustomStage(
        const FRenderStageSlot& Slot,
        FRenderPass* Pass,
        FStageExecuteFn Executor,
        float DefaultPosX,
        float DefaultPosY,
        TArray<FString> TimestampNames = {});

    const FRenderPass* GetActivePass(const FString& StageId) const;
    const FRenderPass* GetPassByTypeName(const FString& StageId, const FString& TypeName) const;

    // Applies a stage implementation change and enforces mutual coupling between TemporalAA=DLRRDenoiserPass and GIDenoiser.
    // Returns an optional user-facing status hint describing any automatic companion stage change.
    FString ApplyStageImplWithCoupling(const FString& StageId, const FString& NewImpl);

    void SetExposure(float InExposure) { ToneMapPass.Exposure = InExposure; }
    float GetExposure() const { return ToneMapPass.Exposure; }
    void SetGIIntensity(float InIntensity) { GIIntensity = std::clamp(InIntensity, 0.0f, 3.0f); }
    float GetGIIntensity() const { return GIIntensity; }
    void SetGIMaxBounces(uint32 InBounces) { GIMaxBounces = std::clamp(InBounces, 1u, 8u); }
    uint32 GetGIMaxBounces() const { return GIMaxBounces; }
    void ResetHistoryResources();

    void BuildFrame(
        FRDGBuilder& Builder,
        const FScene& Scene,
        FGPUScene& GPUScene,
        const FSceneView& View,
        FRDGTextureHandle OutputTarget,
        EPinInspectMode InspectMode = EPinInspectMode::RawPassthrough,
        const FString& InspectPinName = "",
        uint64 FrameIndex = 0,
        const TMap<FString, FString>* InStageImplsSnapshot = nullptr,
        ERenderPipelineMode InPipelineMode = ERenderPipelineMode::Rasterization,
        bool bUseAssetMode = true);

    void BuildFrameForViewport(
        const FString& ViewportId,
        FRDGBuilder& Builder,
        const FScene& Scene,
        FGPUScene& GPUScene,
        const FSceneView& View,
        FRDGTextureHandle OutputTarget,
        EPinInspectMode InspectMode = EPinInspectMode::RawPassthrough,
        const FString& InspectPinName = "",
        uint64 FrameIndex = 0,
        const TMap<FString, FString>* InStageImplsSnapshot = nullptr,
        ERenderPipelineMode InPipelineMode = ERenderPipelineMode::Rasterization,
        bool bUseAssetMode = true);

    void SetLatestCompiledGraph(FRDGCompiledGraphSnapshot Snapshot);
    FRDGCompiledGraphSnapshot GetLatestCompiledGraph() const;
    void SetLatestExecutedReport(FRDGExecutedFrameReport Report);
    FRDGExecutedFrameReport GetLatestExecutedReport() const;
    const FPinInspectPass& GetPinInspectPass() const { return PinInspectPass; }
    TArray<FString> GetPublishedPinNames() const;

    TArray<FStageRuntimeStats> GatherStageStats(const class FDynamicRHI& RHI, const FIntPoint& ViewportSize) const;
    FGPUCullStats GetGPUCullStats() const
    {
        return (GraphAsset.GetStageImpl("Visibility") == "GPUDrivenVisibilityPass")
            ? GPUDrivenVisPass.GetLastCullStats()
            : FGPUCullStats{};
    }

    FGPUSceneSyncPass GPUSceneSyncPass;
    FSkeletalSkinningPass SkeletalSkinningPass;
    FVegetationPass VegetationPass;
    FForwardVisibilityPass ForwardVisPass;
    FGPUDrivenVisibilityPass GPUDrivenVisPass;
    FDeferredDecalPass DeferredDecalPass;
    FCascadedShadowPass CascadedShadowPass;
    FVirtualShadowMapPass VirtualShadowMapPass;
    FMegaLightsPass MegaLightsPass;
    FDynamicWindPass DynamicWindPass;
    FTSRPass TSRPass;
    FStandardDeferredLightingPass StdDeferredPass;
    FClusteredDeferredLightingPass ClusteredDeferredPass;
    FSSGIPass SSGIPass;
    FDDGIPass DDGIPass;
    FHybridGIPass HybridGIPass;
    FReSTIRGIPass ReSTIRGIPass;
    FSVGFDenoiserPass SVGFDenoiserPass;
    FReLAXDenoiserPass ReLAXDenoiserPass;
    FBilateralDenoiserPass BilateralDenoiserPass;
    FDLRRDenoiserPass DLRRPass;
    FSpecularReflectionPass SpecularReflectionPass;
    FLightingCompositePass LightingCompositePass;
    FSkyAndCloudPass SkyAndCloudPass;
    FTranslucencyPass TranslucencyPass;
    FParticleSimulationPass ParticleSimulationPass;
    FParticleAndBillboardPass ParticleAndBillboardPass;
    FTAAPass TAAPass;
    FDLSSPass DLSSPass;
    FUnbiasedPathTracerPass UnbiasedPathTracerPass;
    FReSTIRPTPass ReSTIRPTPass;
    FDirectRayTracingPass DirectRayTracingPass;
    FProgressiveAccumulationPass ProgressiveAccumPass;
    FRayTracingSVGFDenoiserPass RayTracingSVGFDenoiserPass;
    FRayTracingReBLURDenoiserPass RayTracingReBLURDenoiserPass;
    FRayTracingDLRRDenoiserPass RayTracingDLRRDenoiserPass;
    FAccumulationDoFPass AccumulationDoFPass;
    FAutoExposurePass AutoExposurePass;
    FSPDBloomPass SPDBloomPass;
    FToneMappingPass ToneMapPass;
    FPinInspectPass PinInspectPass;

    float GIIntensity = 1.0f;
    uint32 GIMaxBounces = 4;

private:
    void RegisterAllStages();
    void RegisterBuiltinPasses();
    void RegisterBuiltinExecutors();
    void ResetHistoryResources_RenderThread();

    TMap<FString, FRenderViewportState> ViewportStates;

    FRenderGraphAsset GraphAsset;
    TMap<FString, TUniquePtr<FNullRenderPass>> NullPasses;
    TMap<FString, FRenderPass*> PassRegistry;
    TMap<FString, TArray<FString>> PassTimestampNames;
    TMap<FString, FStageExecuteFn> StageExecutors;

    mutable std::mutex DebugSnapshotMutex;
    FRDGCompiledGraphSnapshot LatestCompiledGraph;
    FRDGExecutedFrameReport LatestExecutedReport;
    TArray<FString> LatestPublishedPinNames;

    std::atomic<bool> bPendingHistoryReset{ false };
    bool bInitialized = false;
    FString LastTraditionalGIDenoiser = "SVGFDenoiserPass";
};
