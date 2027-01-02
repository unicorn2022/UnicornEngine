#pragma once

#include "RenderPass.h"
#include "Scene.h"
#include "CascadedShadowPass.h"

class FDynamicRHI;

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

    float ContactShadowLengthCm = 24.0f;
    FRHIBufferRef GetVirtualPageTableBuffer() const { return VirtualPageTableBuffer; }
    FRDGBufferHandle EnsureFramePageTableRDG(FRDGBuilder& Builder, uint64 FrameIndex);

private:
    FRenderPassDesc Desc;
    FRHIComputePipelineStateRef MarkEarlyHiZPagesPSO;
    FRHIComputePipelineStateRef MarkPagesPSO;
    uint64 LastAsyncEarlyMarkedFrame = UINT64_MAX;
    FRDGBufferHandle FrameEarlyPageTableHandle;
    FRHIComputePipelineStateRef AllocPagesPSO;
    FRHIComputePipelineStateRef ContactShadowPSO;
    FRHIBufferRef UniformBuffers[GMaxFramesInFlight];
    FRHIBufferRef VirtualPageTableBuffer;
    FRHIBufferRef AllocCounterBuffer;
    FRHISamplerRef NearestClampSampler;
    bool bPageTablePrimed = false;
};
