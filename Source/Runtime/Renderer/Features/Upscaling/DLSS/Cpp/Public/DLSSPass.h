#pragma once

#include "RenderPass.h"
#include "Scene.h"
#include "DLSSContext.h"

class FDLSSPass final : public FRenderPass
{
public:
    FDLSSPass();

    bool Initialize(FDynamicRHI& RHI);
    void Shutdown();

    const FRenderPassDesc& GetDesc() const override { return Desc; }
    FPassMemoryFootprint GetMemoryFootprint(const FIntPoint& ViewportSize) const override;

    // NOTE: NGX runtime probe reports availability via FNvidiaDLSSContext::IsSuperResAvailable().
    // Keep IsHardwareActive() false until NVSDK_NGX_VULKAN_EvaluateFeature is wired so callers
    // safely fall back to TAAPass instead of reading an uninitialized output texture.
    bool IsHardwareActive() const { return false; }

    // Evaluates DLSS-SR / DLAA if NGX runtime is available; otherwise returns nullptr so caller falls back to TAAPass.
    FRDGTextureHandle AddToRDG(
        FRDGBuilder& Builder,
        FRDGTextureHandle ColorHDR,
        const FGBufferTargets& GBuffer,
        const FSceneView& View);

private:
    FRenderPassDesc Desc;
};
