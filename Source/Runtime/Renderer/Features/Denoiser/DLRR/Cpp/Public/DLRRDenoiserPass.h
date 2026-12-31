#pragma once

#include "RenderPass.h"
#include "Scene.h"
#include "DLSSContext.h"
#include "PathTracingPass.h"

class FDLRRDenoiserPass final : public FRenderPass
{
public:
    FDLRRDenoiserPass();

    bool Initialize(FDynamicRHI& RHI);
    void Shutdown();

    const FRenderPassDesc& GetDesc() const override { return Desc; }
    FPassMemoryFootprint GetMemoryFootprint(const FIntPoint& ViewportSize) const override;

    bool IsHardwareActive() const { return FNvidiaDLSSContext::Get().IsRayReconAvailable() && GuidePackPSO != nullptr; }

    // Packs physical G-Buffer guides and evaluates NVIDIA NGX DLSS Ray Reconstruction (DLRR).
    // Returns invalid handle if NGX DLRR is unavailable so caller falls back to SVGFDenoiserPass.
    FIntPoint GetRenderSize(const FIntPoint& DisplaySize) const;

    // Evaluates unified full-frame NVIDIA NGX Ray Reconstruction (DLUnified) on combined linear HDR scene color
    // (Direct + modulated Diffuse GI + Specular) and upscales RenderView.ViewportSize -> DisplaySize in a single pass.
    FRDGTextureHandle AddUnifiedToRDG(
        FRDGBuilder& Builder,
        FRDGTextureHandle CombinedSceneHDR,
        const FGBufferTargets& GBuffer,
        const FSceneView& RenderView,
        const FIntPoint& DisplaySize);

    FRDGTextureHandle AddToRDG(
        FRDGBuilder& Builder,
        FRDGTextureHandle NoisyGI,
        const FGBufferTargets& GBuffer,
        const FSceneView& View);

private:
    FRenderPassDesc Desc;
    FRHIComputePipelineStateRef GuidePackPSO;
};

// Pure Ray Tracing Stage wrapper for NVIDIA NGX DLSS Ray Reconstruction (DLRR)
// (Stage: RayTracingDenoiser). Reuses the shared DLRRGuidePack shader (Mode 1)
// and FNvidiaDLSSContext::EvaluateRayReconstruction().
class FRayTracingDLRRDenoiserPass final : public FRenderPass
{
public:
    FRayTracingDLRRDenoiserPass();

    bool Initialize(FDynamicRHI& RHI);
    void Shutdown();

    const FRenderPassDesc& GetDesc() const override { return Desc; }
    FPassMemoryFootprint GetMemoryFootprint(const FIntPoint& ViewportSize) const override;

    bool IsHardwareActive() const { return FNvidiaDLSSContext::Get().IsRayReconAvailable() && GuidePackPSO != nullptr; }

    FRDGTextureHandle AddToRDG(
        FRDGBuilder& Builder,
        FRDGTextureHandle InputHDR,
        const FPathTracingGuides& Guides,
        const FSceneView& View);

private:
    FRenderPassDesc Desc;
    FRHIComputePipelineStateRef GuidePackPSO;
};
