#pragma once

#include "RenderPass.h"
#include "Scene.h"
#include "SharedGpuTypes.h"

struct FCascadedShadowData
{
    FRDGTextureHandle ShadowAtlas;
    FRDGTextureHandle LocalShadowAtlas;
    FRDGTextureHandle ContactShadowMask;
    FRDGBufferHandle  VSMPageTable;
    FRDGBufferHandle  VSMPhysicalPool;
    FRHIBufferRef ShadowDataBuffer;
    TArray<int32> PointLightShadowSlots;

    int32 GetPointShadowSlot(uint32 LightIdx) const
    {
        return (LightIdx < PointLightShadowSlots.size()) ? PointLightShadowSlots[LightIdx] : -1;
    }
};

struct FPointShadowTileAlloc
{
    uint32 LightIndex = 0;
    uint32 Slot = 0;
    uint32 TileSizePx = 128; // 512, 256, or 128
    uint32 FaceX[6]{};
    uint32 FaceY[6]{};
};

enum class EShadowCullingContextMode : uint8
{
    SharedSequential = 0, // 所有阴影 Pass 共用 1 份 Culling Context，依次剔除→绘制（省显存）
    PerPassParallel  = 1  // 每个阴影视口各自 1 份独立 Culling Context，一次性并行剔除（空间换时间）
};

// GPU-Driven culling context backing either 1 shared sequential slot or N independent parallel slots
// (e.g. 4 CSM cascades = 4 contexts, or 4 CSM + K point lights = 4 + 6K contexts).
struct FShadowCullingContext
{
    static constexpr uint32 MaxTotalShadowViews = 4u + 8u * 6u; // 52 views

    FRHIBufferRef VisibleListOrArgsBuffer;
    FRHIBufferRef VisibleCountBuffer;
    FRHIBufferRef MeshTaskArgsBuffer;
    FRHIBufferRef MaskedListOrArgsBuffer;
    FRHIBufferRef MaskedCountBuffer;
    FRHIBufferRef MaskedMeshTaskArgsBuffer;
    FRHIBufferRef ViewUniformBuffers[GMaxFramesInFlight];
    FRHIBufferRef ReadbackBuffers[GMaxFramesInFlight];
    uint32 ReadbackTotalClusters[GMaxFramesInFlight]{};
    uint32 ReadbackActiveViews[GMaxFramesInFlight]{};
    uint32 ReadbackPointLightCount[GMaxFramesInFlight]{};
    uint32 ReadbackContextCount[GMaxFramesInFlight]{};
    EShadowCullingContextMode ReadbackContextMode[GMaxFramesInFlight]{};
    bool bReadbackReady[GMaxFramesInFlight]{};
    uint32 Capacity = 0;
    uint32 ContextCount = 0;
    uint32 ElementStrideBytes = sizeof(FGPUDrawIndexedIndirectCommand);

    bool EnsureCapacity(class FDynamicRHI& RHI, uint32 RequiredMeshlets, uint32 RequiredContexts, bool bMeshShaderPath);
    uint64 GetBufferBytes() const;
    void Shutdown();
};

struct FShadowCullStats
{
    bool bValid = false;
    bool bGPUDriven = false;
    bool bMeshShader = false;
    EShadowCullingContextMode ContextMode = EShadowCullingContextMode::SharedSequential;
    uint32 ContextCount = 0;
    uint64 CullContextBytes = 0;
    uint32 TotalClusters = 0;
    uint32 ActiveViews = 0;
    uint32 CascadeVisible[4]{};
    uint32 PointLightVisible[8]{};
    uint32 PointLightCount = 0;
};

class FCascadedShadowPass final : public FRenderPass
{
public:
    static constexpr uint32 AtlasResolution = 4096;
    static constexpr uint32 CascadeCount = 4;
    static constexpr uint32 MaxPointShadowLights = 8;
    static constexpr uint32 LocalAtlasResolution = 2048;
    static constexpr uint32 LocalAtlasBaseCell = 128; // 16x16 grid of 128px base cells

    // Distance/radius priority dynamic tile allocator (512^2 / 256^2 / 128^2 per cube face)
    static TArray<FPointShadowTileAlloc> AllocatePointShadowAtlasTiles(
        const TArray<FPointLightData>& PointLights,
        const FVector& CameraPos,
        uint32 MaxLights = MaxPointShadowLights);

    // Extracts 6 normalized Reverse-Z frustum planes (Left, Right, Bottom, Top, Far, Near)
    static void ExtractNormalizedFrustumPlanes(const FMatrix& VP, UNICORN_FLOAT4 OutPlanes[6]);

    FCascadedShadowPass();

    const FRenderPassDesc& GetDesc() const override { return Desc; }
    FPassMemoryFootprint GetMemoryFootprint(const FIntPoint& ViewportSize) const override;

    bool Initialize(class FDynamicRHI& RHI);
    void Shutdown();

    bool IsUsingMeshShader() const { return bUseMeshShaderPath; }
    FShadowCullStats GetLastCullStats() const;

    FCascadedShadowData AddToRDG(
        FRDGBuilder& Builder,
        const FScene& Scene,
        const FSceneView& View,
        uint64 FrameIndex = 0,
        const TArray<struct FSkinnedShadowDrawItem>* SkinnedShadowItems = nullptr,
        const class FGPUScene* GPUScene = nullptr,
        const class FVirtualShadowMapPass* OptionalVSM = nullptr);

    bool bUseGPUDriven = true;
    EShadowCullingContextMode CullingContextMode = EShadowCullingContextMode::SharedSequential;

private:
    FRenderPassDesc Desc;
    FRHIGraphicsPipelineStateRef DepthPSO;               // Fallback & skeletal skinned draws
    FRHIGraphicsPipelineStateRef IndirectDepthPSO;       // GPU-Driven Alpha-Masked / Double-Sided DrawIndexedIndirectCount
    FRHIGraphicsPipelineStateRef OpaqueIndirectDepthPSO; // GPU-Driven Opaque Depth-Only (no PS, ECullMode::Back)
    FRHIGraphicsPipelineStateRef MeshDepthPSO;           // GPU-Driven Alpha-Masked / Double-Sided VK_EXT_mesh_shader
    FRHIGraphicsPipelineStateRef OpaqueMeshDepthPSO;     // GPU-Driven Opaque Depth-Only VK_EXT_mesh_shader (no PS, ECullMode::Back)
    FRHIComputePipelineStateRef CullPSO;           // ShadowCullCS
    FRHIComputePipelineStateRef BuildTaskArgsPSO;  // ShadowBuildTaskArgsCS
    bool bUseMeshShaderPath = false;

    FShadowCullingContext SharedCullCtx;
    FRHIBufferRef ShadowDataBuffers[GMaxFramesInFlight];
    FRHISamplerRef NearestClampSampler;
    FRHISamplerRef LinearWrapSampler;
    uint32 FrameSlot = 0;

    mutable std::mutex CullStatsMutex;
    FShadowCullStats LastCullStats{};
};
