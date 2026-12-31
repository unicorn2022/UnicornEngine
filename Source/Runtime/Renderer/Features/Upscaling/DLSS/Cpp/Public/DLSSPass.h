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

    bool IsHardwareActive() const { return FNvidiaDLSSContext::Get().IsSuperResAvailable(); }

    FIntPoint GetRenderSize(const FIntPoint& DisplaySize) const;

    // Evaluates NVIDIA NGX DLSS-SR / DLAA when available; otherwise returns invalid handle so caller falls back to TAAPass.
    FRDGTextureHandle AddToRDG(
        FRDGBuilder& Builder,
        FRDGTextureHandle ColorHDR,
        const FGBufferTargets& GBuffer,
        const FSceneView& RenderView,
        const FIntPoint& DisplaySize);

private:
    FRenderPassDesc Desc;
};
