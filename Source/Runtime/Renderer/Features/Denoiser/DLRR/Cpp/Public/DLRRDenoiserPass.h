#pragma once

#include "RenderPass.h"
#include "Scene.h"
#include "DLSSContext.h"

class FDLRRDenoiserPass final : public FRenderPass
{
public:
    FDLRRDenoiserPass();

    bool Initialize(FDynamicRHI& RHI);
    void Shutdown();

    const FRenderPassDesc& GetDesc() const override { return Desc; }
    FPassMemoryFootprint GetMemoryFootprint(const FIntPoint& ViewportSize) const override;

    // NOTE: NGX runtime probe reports availability via FNvidiaDLSSContext::IsRayReconAvailable().
    // Keep IsHardwareActive() false until NVSDK_NGX_VULKAN_EvaluateFeature is wired so callers
    // safely fall back to SVGFDenoiserPass instead of reading an uninitialized output texture.
    bool IsHardwareActive() const { return false; }

    // Packs physical G-Buffer guides (DiffuseAlbedo, SpecularAlbedo, NormalRoughness) for DLRR
    // and evaluates DLSS Ray Reconstruction when active; otherwise returns invalid handle for fallback.
    FRDGTextureHandle AddToRDG(
        FRDGBuilder& Builder,
        FRDGTextureHandle NoisyGI,
        const FGBufferTargets& GBuffer,
        const FSceneView& View);

private:
    FRenderPassDesc Desc;
    FRHIComputePipelineStateRef GuidePackPSO;
};
