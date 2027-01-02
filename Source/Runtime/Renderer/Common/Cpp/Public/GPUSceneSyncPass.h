#pragma once

#include "RenderPass.h"
#include "GPUScene.h"

class FDynamicRHI;
struct FSkinnedRTInstanceInput;

class FGPUSceneSyncPass final : public FRenderPass
{
public:
    FGPUSceneSyncPass();

    const FRenderPassDesc& GetDesc() const override { return Desc; }
    FPassMemoryFootprint GetMemoryFootprint(const FIntPoint& ViewportSize) const override;

    void AddToRDG(
        FRDGBuilder& Builder,
        FDynamicRHI& RHI,
        FGPUScene& GPUScene,
        const FScene& Scene,
        TSpan<const FSkinnedRTInstanceInput> SkinnedInputs,
        uint64 FrameIndex);

private:
    FRenderPassDesc Desc;
};
