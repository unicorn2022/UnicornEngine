#pragma once

#include "RenderPass.h"
#include "Scene.h"
#include "CascadedShadowPass.h"

class FDynamicRHI;
class FGPUScene;

// ============================================================================
// UE 5.9 Virtual Shadow Maps (VSM) & Screen-Space Contact Shadow Pass
// - 16K x 16K Virtual Shadow Page Table (128x128 pages of 128x128 texels)
// - Pooled Physical Page Pool + temporal static page caching
// - Screen-Space Contact Shadow sub-texel raymarch mask
// ============================================================================
class FVirtualShadowMapPass final : public FRenderPass
{
public:
    static constexpr uint32 VirtualPageDim    = 128;  // 128 * 128px = 16,384^2 virtual resolution
    static constexpr uint32 PhysicalPoolDimPx = 4096; // 32x32 physical pages = 1,024 physical tiles
    static constexpr uint32 MaxPhysicalPages  = (PhysicalPoolDimPx / 128u) * (PhysicalPoolDimPx / 128u);

    FVirtualShadowMapPass();

    const FRenderPassDesc& GetDesc() const override { return Desc; }
    FPassMemoryFootprint GetMemoryFootprint(const FIntPoint& ViewportSize) const override;
    void ResetHistoryResources() override;

    bool Initialize(FDynamicRHI& RHI);
    void Shutdown();

    // Computes camera-centered, virtual-page-snapped directional ortho Reverse-Z matrix (shared with GPUDriven Multi-View cull)
    static FMatrix ComputeDirectionalVSMViewProj(
        const FScene& Scene,
        const FSceneView& View,
        uint32 InVirtualPageDim,
        float& OutHalfExtentCm,
        FIntPoint* OutSnappedPageOrigin = nullptr);

    void AddAsyncEarlyHiZPageMarkToRDG(
        FRDGBuilder& Builder,
        FRDGTextureHandle Phase1HiZHandle,
        const FScene& Scene,
        const FSceneView& View,
        uint64 FrameIndex = 0);

    FRDGTextureHandle AddContactAndPageManagementToRDG(
        FRDGBuilder& Builder,
        const FGBufferTargets& GBuffer,
        const FScene& Scene,
        const FSceneView& View,
        uint64 FrameIndex = 0);

    void AddPhysicalPageRasterToRDG(
        FRDGBuilder& Builder,
        const FGPUScene& GPUScene,
        FRHIBufferRef ShadowClustersBuf,
        FRHIBufferRef ShadowClusterCountBuf,
        FRDGBufferHandle ShadowClustersRDG,
        FRDGBufferHandle ShadowClusterCountRDG,
        const FScene& Scene,
        const FSceneView& View,
        uint64 FrameIndex = 0);

    FRHIBufferRef GetPhysicalDepthPoolBuffer() const { return PhysicalDepthPoolBuffer; }
    FRHIBufferRef GetLargeShadowIndirectArgsBuffer() const { return LargeShadowDrawArgsBuffer; }
    FRDGBufferHandle GetFramePhysicalPoolRDG() const { return FramePhysicalPoolHandle; }
    FRDGTextureHandle GetFrameContactShadowMaskRDG() const { return FrameContactShadowMaskHandle; }
    FRDGBufferHandle GetFramePageTableRDG() const { return FrameEarlyPageTableHandle; }
    const FMatrix& GetFrameLightViewProj() const { return FrameLightViewProj; }
    float GetFrameHalfExtentCm() const { return FrameHalfExtentCm; }
    bool IsFrameVSMValid() const { return bFrameVSMValid; }

    float ContactShadowLengthCm = 24.0f;
    FRHIBufferRef GetVirtualPageTableBuffer() const { return VirtualPageTableBuffer; }
    FRDGBufferHandle EnsureFramePageTableRDG(FRDGBuilder& Builder, uint64 FrameIndex);

private:
    FRenderPassDesc Desc;
    FRHIComputePipelineStateRef MarkEarlyHiZPagesPSO;
    FRHIComputePipelineStateRef MarkPagesPSO;
    uint64 LastAsyncEarlyMarkedFrame = UINT64_MAX;
    uint64 LastDirtyHandlesFrame = UINT64_MAX;
    FRDGBufferHandle FrameEarlyPageTableHandle;
    FRDGBufferHandle FrameDirtyListHandle;
    FRDGBufferHandle FrameDirtyCountHandle;
    FRDGBufferHandle FrameDirtyClearArgsHandle;
    FRDGBufferHandle FramePhysicalPoolHandle;
    FRDGTextureHandle FrameContactShadowMaskHandle;
    FMatrix FrameLightViewProj = FMatrix::Identity();
    float FrameHalfExtentCm = 2000.0f;
    bool bFrameVSMValid = false;
    FRHIComputePipelineStateRef AllocPagesPSO;
    FRHIComputePipelineStateRef BuildDirtyClearArgsPSO;
    FRHIComputePipelineStateRef ClearDirtyPhysPagesPSO;
    FRHIComputePipelineStateRef ClassifyShadowClustersPSO;
    FRHIComputePipelineStateRef BuildShadowRasterArgsPSO;
    FRHIComputePipelineStateRef RasterMicroClustersSWPSO;
    FRHIComputePipelineStateRef ContactShadowPSO;
    FRHIBufferRef UniformBuffers[GMaxFramesInFlight];
    FRHIBufferRef AsyncUniformBuffers[GMaxFramesInFlight];
    FRHIBufferRef RasterUniformBuffers[GMaxFramesInFlight];
    FRHIBufferRef VirtualPageTableBuffer;
    FRHIBufferRef AllocCounterBuffer;
    FRHIBufferRef DirtyPageListBuffer;
    FRHIBufferRef DirtyPageCountBuffer;
    FRHIBufferRef DirtyPageClearArgsBuffer;
    FRHIBufferRef PhysicalDepthPoolBuffer;
    FRHIBufferRef SWShadowClusterListBuffer;
    FRHIBufferRef SWShadowClusterCountBuffer;
    FRHIBufferRef LargeShadowClusterListBuffer;
    FRHIBufferRef LargeShadowClusterCountBuffer;
    FRHIBufferRef SWShadowDispatchArgsBuffer;
    FRHIBufferRef LargeShadowDrawArgsBuffer;
    uint32 ShadowRasterCapacity = 0;
    void EnsurePhysicalRasterResources(FDynamicRHI& RHI, uint32 RequiredClusters);
    FRHISamplerRef NearestClampSampler;
    FRHISamplerRef LinearRepeatSampler;
    bool bPageTablePrimed = false;
    FIntPoint CachedVSMSnappedOrigin{ 0, 0 };
    FVector CachedVSMSunDir{ 0.0f, 0.0f, 1.0f };
    float CachedVSMHalfExtent = 0.0f;
};
