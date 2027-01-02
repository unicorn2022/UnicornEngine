#pragma once

#include "RenderPass.h"
#include "GPUScene.h"
class FVirtualShadowMapPass;

struct FGPUCullStats
{
    uint32 TotalClusters         = 0;
    uint32 VisibleClusters       = 0;
    uint32 Phase1VisibleClusters = 0;
    uint32 Phase2VisibleClusters = 0;
    uint32 CulledClusters        = 0;
    bool   bValid                = false;
};

struct FVisibilityDebugOutputs
{
    FRDGTextureHandle VisibilityBuffer;
    FRDGTextureHandle ClusterID;
    FRDGTextureHandle MaterialDepth;
};

class FGPUDrivenVisibilityPass final : public FRenderPass
{
public:
    FGPUDrivenVisibilityPass();

    bool Initialize(FDynamicRHI& RHI);
    void Shutdown();

    const FRenderPassDesc& GetDesc() const override { return Desc; }
    FPassMemoryFootprint GetMemoryFootprint(const FIntPoint& ViewportSize) const override;
    FGPUCullStats GetLastCullStats() const;
    static bool GForceDisableMeshShader;
    bool IsUsingMeshShader() const { return bUseMeshShaderPath; }
    FRHIBufferRef GetVSMShadowClusterBuffer() const { return VSMShadowClusterBuffer; }
    FRHIBufferRef GetVSMShadowClusterCountBuffer() const { return VSMShadowClusterCountBuffer; }
    FRDGBufferHandle GetFrameVSMShadowClusterRDG() const { return FrameVSMShadowClusterHandle; }
    FRDGBufferHandle GetFrameVSMShadowClusterCountRDG() const { return FrameVSMShadowClusterCountHandle; }

    // Orchestrates 5 RDG passes:
    //   1. Phase1 Cull & Raster (Frustum + Prev-frame Hi-Z -> VisibilityBuffer + SceneDepth)
    //   2. Build Hi-Z Pyramid (Phase 1)
    //   3. Phase2 Disocclusion Cull & Raster (Current Hi-Z -> append to VisibilityBuffer + SceneDepth)
    //   4. Build Hi-Z Pyramid (Final, kept in SRVCompute for next frame & SSGI)
    //   5. Visibility Resolve (analytic barycentrics -> standardized GBufferA/B/C + MotionVector)
    FGBufferTargets AddToRDG(
        FRDGBuilder& Builder,
        FGPUScene& GPUScene,
        const FSceneView& View,
        FRDGTextureHandle* OutHiZHandle = nullptr,
        uint64 FrameIndex = 0,
        const FScene* SceneForSync = nullptr,
        FVirtualShadowMapPass* AsyncEarlyVSMPass = nullptr,
        FVisibilityDebugOutputs* OutDebugOutputs = nullptr);

    void RebuildHiZAfterDynamicDepth(
        FRDGBuilder& Builder,
        FRDGTextureHandle SceneDepth,
        FRDGTextureHandle HiZHandle,
        const FIntPoint& ViewportSize);

private:
    bool EnsureHiZResources(FDynamicRHI& RHI, uint32 ViewportW, uint32 ViewportH);
    void EnsureCullBuffers(FDynamicRHI& RHI, uint32 RequiredInstances);
    void ReleaseHiZResources();

    FRenderPassDesc Desc;
    FRHIComputePipelineStateRef InstanceCullPSO;
    FRHIComputePipelineStateRef Phase2InstanceCullPSO;
    FRHIBufferRef OccludedInstanceListBuffer;
    FRHIBufferRef OccludedInstanceCountBuffer;
    FRHIComputePipelineStateRef BuildDispatchArgsPSO;
    FRHIComputePipelineStateRef HierarchyCullPSO;
    FRHIComputePipelineStateRef InitPersistentQueuePSO;
    FRHIComputePipelineStateRef PersistentHierarchyCullPSO;
    FRHIBufferRef PersistentQueueStateBuffer;
    FRHIBufferRef VSMShadowClusterBuffer;
    FRHIBufferRef VSMShadowClusterCountBuffer;
    FRDGBufferHandle FrameVSMShadowClusterHandle;
    FRDGBufferHandle FrameVSMShadowClusterCountHandle;
    FRHIBufferRef MultiViewShadowUniformBuffers[GMaxFramesInFlight];
    FRHIComputePipelineStateRef Phase1ClusterCullPSO;
    FRHIComputePipelineStateRef Phase2ClusterCullPSO;
    FRHIComputePipelineStateRef HiZMip0PSO;
    FRHIComputePipelineStateRef HiZDownsamplePSO;
    FRHIComputePipelineStateRef HiZSpdTailPSO;
    FRHIGraphicsPipelineStateRef VisMeshOpaquePSO;
    FRHIGraphicsPipelineStateRef VisMeshPSO;
    FRHIGraphicsPipelineStateRef CompactVisRasterOpaquePSO;
    FRHIGraphicsPipelineStateRef CompactVisRasterPSO;
    FRHIGraphicsPipelineStateRef VisResolvePSO;
    FRHIGraphicsPipelineStateRef SWDepthCommitPSO;
    FRHIComputePipelineStateRef VisTileClassifyPSO;
    FRHIComputePipelineStateRef BuildVisTileArgsPSO;
    FRHIComputePipelineStateRef VisTileRadixSortPSO;
    FRHIComputePipelineStateRef ResolveSimpleTilePSO;
    FRHIComputePipelineStateRef ResolveComplexTilePSO;
    FRHIComputePipelineStateRef VisDebugExportPSO;
    FRHIBufferRef SimpleTileListBuffer;
    FRHIBufferRef ComplexTileListBuffer;
    FRHIBufferRef SortedSimpleTileListBuffer;
    FRHIBufferRef SortedComplexTileListBuffer;
    FRHIBufferRef TileBinCountersBuffer;
    FRHIBufferRef TileBinIndirectArgsBuffer;
    uint32 TileBinCapacity = 0;
    FRHIComputePipelineStateRef BuildMeshTaskArgsPSO;
    FRHIComputePipelineStateRef BuildCompactDispatchArgsPSO;
    FRHIComputePipelineStateRef CompactTrianglesPSO;
    FRHIComputePipelineStateRef NaniteSWRasterPSO;
    FRHIGraphicsPipelineStateRef NaniteMergeSWPSO;
    FRHISamplerRef GetMaterialLinearSampler(float MipLodBias);

    bool bUseMeshShaderPath = false;
    bool bUseNaniteSWRaster = false;
    bool bUnifiedVisBuffer64 = false;
    FRHISamplerRef NearestClampSampler;
    FRHISamplerRef LinearRepeatSampler;
    static constexpr uint32 MaxMipBiasSteps = 13; // 0.0 down to -3.0 in 0.25 LOD steps
    FRHISamplerRef BiasedLinearRepeatSamplers[MaxMipBiasSteps];

    // Ping-pong persistent Hi-Z pyramids (R32_SFLOAT, half-res base mip, up to 8 mips)
    FRHITextureRef HiZTextures[2];
    uint32 HiZWidth = 0;
    uint32 HiZHeight = 0;
    uint32 HiZMipCount = 0;
    uint32 HiZReadIdx = 0;
    bool bHasPrevHiZ = false;
    bool bHiZInitialized[2]{ false, false };
    FMatrix PrevViewMatrix = FMatrix::Identity();
    float PrevProjP00 = 1.0f;
    float PrevProjP11 = -1.0f;
    float PrevNearZ = 10.0f;
    bool bHasPrevViewParams = false;
    FIntPoint CachedViewportSize{ 0, 0 };

    // Persistent GPU-Driven culling & indirect buffers (grown on demand)
    FRHIBufferRef DrawArgsBuffer;
    FRHIBufferRef DrawCountBuffer;
    FRHIBufferRef MeshTaskArgsBuffer;
    FRHIBufferRef CompactDispatchArgsBuffer;
    FRHIBufferRef CompactedIndexBuffer;
    FRHIBufferRef CompactedMetaBuffer;
    FRHIBufferRef CompactedDrawArgsBuffer;
    uint32 CompactedTriCapacity = 0;
    FRHIBufferRef OccludedListBuffer;
    FRHIBufferRef OccludedCountBuffer;
    FRHIBufferRef CandidateNodeQueueBuffers[2];
    FRHIBufferRef CandidateNodeCountBuffers[2];
    FRHIBufferRef CandidateClusterBuffer;
    FRHIBufferRef CandidateClusterCountBuffer;
    FRHIBufferRef IndirectDispatchArgsBuffer;
    FRHIBufferRef VisibleClustersBuffer;
    FRHIBufferRef VisibleClusterCountBuffer;
    FRHIBufferRef SWClusterListBuffer;
    FRHIBufferRef SWClusterCountBuffer;
    FRHIBufferRef SWDispatchArgsBuffer;
    FRHIBufferRef VisBuffer64;
    uint32 VisBuffer64Width = 0;
    uint32 VisBuffer64Height = 0;
    uint32 HierarchyQueueCapacity = 0;
    FRHIBufferRef CameraMatrixBuffers[GMaxFramesInFlight]; // 128B each: ViewProj + PrevViewProj (ring-buffered per frame in flight)
    FRHIBufferRef CullReadbackBuffers[GMaxFramesInFlight]; // 16B each: [0]=Phase1Visible, [1]=Phase2Visible (zero-stall host readback)
    uint32 ReadbackSlotTotal[GMaxFramesInFlight]{};
    bool   bReadbackSlotReady[GMaxFramesInFlight]{};
    std::atomic<uint32> LastTotalClusters{ 0 };
    std::atomic<uint32> LastPhase1Visible{ 0 };
    std::atomic<uint32> LastPhase2Visible{ 0 };
    std::atomic<bool>   bHasCullStats{ false };
    uint32 CameraSlotIndex = 0;
    uint32 BufferInstanceCapacity = 0;
};
