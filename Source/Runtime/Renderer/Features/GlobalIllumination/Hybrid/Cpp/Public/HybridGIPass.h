#pragma once

#include "RenderPass.h"
#include "SSGIPass.h"
#include "DDGIPass.h"

class FHybridGIPass final : public FRenderPass
{
public:
    FHybridGIPass();

    void BindSubPasses(const FSSGIPass* InSSGI, const FDDGIPass* InDDGI)
    {
        SSGIPass = InSSGI;
        DDGIPass = InDDGI;
    }

    const FRenderPassDesc& GetDesc() const override { return Desc; }
    FPassMemoryFootprint GetMemoryFootprint(const FIntPoint& ViewportSize) const override;

private:
    FRenderPassDesc Desc;
    const FSSGIPass* SSGIPass = nullptr;
    const FDDGIPass* DDGIPass = nullptr;
};
