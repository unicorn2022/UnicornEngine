#include "GPUDrivenVisibilityPass.h"
#include "VirtualShadowMapPass.h"
#include "UE59ExtendedGpuTypes.h"
#include "DynamicRHI.h"
#include "ShaderCompiler.h"

namespace
{
    struct FHierarchyCullPC
    {
        uint32 CameraBufferIdx;
        uint32 InstanceBufferIdx;
        uint32 BVHNodeBufferIdx;
        uint32 InstanceRootBufIdx;
        uint32 MeshletBufferIdx;
        uint32 ClusterLODInfoBufIdx;
        uint32 QueueInBufIdx;
        uint32 CountInBufIdx;
        uint32 QueueOutBufIdx;
        uint32 CountOutBufIdx;
        uint32 DrawArgsBufIdx;
        uint32 DrawCountBufIdx;
        uint32 HiZTexIdx;
        uint32 SamplerIdx;
        uint32 ItemCount;
        uint32 MaxQueueCapacity;
        float PixelErrorThreshold;
        float ProjScaleY;
        uint32 HiZWidth;
        uint32 HiZHeight;
        uint32 HiZMipCount;
        uint32 Flags; // bit0=bUseHiZ, bit1=bUsePrevVP, bit2=bResetOutCount, bit3=bEnableConeCull, bit4=bEnableSWRaster, bit5=bOneGroupPerItem, bit6=bEnableMultiViewVSM
        uint32 OccludedBufIdx;
        uint32 OccludedCountBufIdx;
        uint32 VisibleClustersBufIdx;
        uint32 VisibleClusterCountBufIdx;
        float SWPixelThreshold;
        uint32 OverrideBufferIdx;
        uint32 ClusterPageTableBufIdx;
        uint32 MeshletPageMapBufIdx;
        uint32 PageFaultQueueBufIdx;
        uint32 PageFaultCountBufIdx;
    };
    static_assert(sizeof(FHierarchyCullPC) == 128, "FHierarchyCullPC must be 128 bytes");

    struct FNaniteSWRasterPC
    {
        float ViewProj[16];
        uint32 InstanceBufferIdx;
        uint32 MeshletBufferIdx;
        uint32 VisibleClustersBufIdx;
        uint32 VertexPoolIdx;
        uint32 UniqueVertBufIdx;
        uint32 LocalTriBufIdx;
        uint32 SWClusterListIdx;
        uint32 SWClusterCountIdx;
        uint32 VisBuffer64Idx;
        uint32 ViewportWidth;
        uint32 ViewportHeight;
        uint32 EarlyHiZTexIdx;
        uint32 HiZWidth;
        uint32 HiZHeight;
        uint32 bEnableEarlyHiZ;
        uint32 Pad0;
    };
    static_assert(sizeof(FNaniteSWRasterPC) == 128, "FNaniteSWRasterPC must be 128 bytes");

    struct FNaniteMergeSWPC
    {
        uint32 VisBuffer64Idx;
        uint32 ViewportWidth;
        uint32 ViewportHeight;
        uint32 Pad;
    };
    static_assert(sizeof(FNaniteMergeSWPC) == 16, "FNaniteMergeSWPC must be 16 bytes");

    struct FHiZPushConstants
    {
        uint32 SrcIdx;
        uint32 DstUavIdx;
        uint32 SrcWidth;
        uint32 SrcHeight;
        uint32 DstWidth;
        uint32 DstHeight;
        uint32 VisBuffer64Idx;
        uint32 Pad0;
    };
    static_assert(sizeof(FHiZPushConstants) == 32, "FHiZPushConstants must be 32 bytes");

    struct FResolvePC
    {
        uint32 CameraBufferIdx;
        uint32 VisBufferUavIdx;
        uint32 InstanceBufferIdx;
        uint32 MeshletBufferIdx;
        uint32 MeshletInstanceBufferIdx;
        uint32 VertexPoolIdx;
        uint32 IndexPoolIdx;
        uint32 MaterialBufferIdx;
        uint32 LinearSamplerIdx;
        uint32 ViewportWidth;
        uint32 ViewportHeight;
        uint32 OverrideBufferIdx;
        uint32 VisBuffer64Idx;
        uint32 Pad0;
        uint32 Pad1;
        uint32 Pad2;
    };
    static_assert(sizeof(FResolvePC) == 64, "FResolvePC must be 64 bytes");

    struct FVisTileResolvePC
    {
        uint32 CameraBufferIdx;
        uint32 VisBufferSrvIdx;
        uint32 InstanceBufferIdx;
        uint32 MeshletBufferIdx;
        uint32 MeshletInstanceBufferIdx;
        uint32 VertexPoolIdx;
        uint32 IndexPoolIdx;
        uint32 MaterialBufferIdx;
        uint32 LinearSamplerIdx;
        uint32 ViewportWidth;
        uint32 ViewportHeight;
        uint32 OverrideBufferIdx;
        uint32 VisBuffer64Idx;
        uint32 SimpleTileListBufIdx;
        uint32 ComplexTileListBufIdx;
        uint32 TileCountersBufIdx;
        uint32 TileIndirectArgsBufIdx;
        uint32 GBufferAUavIdx;
        uint32 GBufferBUavIdx;
        uint32 GBufferCUavIdx;
        uint32 MotionVecUavIdx;
        uint32 SortedSimpleTileBufIdx;
        uint32 SortedComplexTileBufIdx;
        uint32 Pad2;
    };
    static_assert(sizeof(FVisTileResolvePC) == 96, "FVisTileResolvePC must be 96 bytes");

    struct FMeshVisPC
    {
        float ViewProj[16];
        uint32 InstanceBufferIdx;
        uint32 MeshletBufferIdx;
        uint32 MeshletInstanceBufferIdx;
        uint32 MaterialBufferIdx;
        uint32 LinearSamplerIdx;
        uint32 VertexPoolIdx;
        uint32 UniqueVertBufIdx;
        uint32 LocalTriBufIdx;
        uint32 VisibleListIdx;
        uint32 VisibleCountIdx;
        uint32 OverrideBufferIdx;
        uint32 PackViewportWH;
        uint32 VisBuffer64Idx;
        uint32 Pad0;
        uint32 Pad1;
        uint32 Pad2;
    };
    static_assert(sizeof(FMeshVisPC) == 128, "FMeshVisPC must be 128 bytes");

    struct FCompactPC
    {
        float ViewProj[16];
        uint32 InstanceBufferIdx;
        uint32 MeshletBufferIdx;
        uint32 MeshletInstanceBufferIdx;
        uint32 VertexPoolIdx;
        uint32 IndexPoolIdx;
        uint32 VisibleListIdx;
        uint32 VisibleCountIdx;
        uint32 MeshTaskArgsOrVis64Idx;
        uint32 CompactedIndexBufIdx;
        uint32 CompactedMetaBufIdx;
        uint32 CompactedDrawArgsIdx;
        uint32 MaterialBufferIdx;
        uint32 LinearSamplerIdx;
        uint32 PackViewportWH;
        uint32 OverrideBufferIdx;
        uint32 MaxCompactedTris;
    };
    static_assert(sizeof(FCompactPC) == 128, "FCompactPC must be 128 bytes");

    struct FCameraMatricesGPU
    {
        float ViewProj[16];              //   0..63  (jittered for raster/resolve barycentrics)
        float PrevViewProj[16];          //  64..127
        float CameraPos[3];              // 128..139
        float Pad;                       // 140..143
        float ViewProjUnjittered[16];    // 144..207
        float PrevViewProjUnjittered[16];// 208..271
        float InvViewProjUnjittered[16]; // 272..335
        float CurrView[16];              // 336..399
        float PrevView[16];              // 400..463
        float CurrProjP00;               // 464..467
        float CurrProjP11;               // 468..471
        float CurrNearZ;                 // 472..475
        float Pad1;                      // 476..479
        float PrevProjP00;               // 480..483
        float PrevProjP11;               // 484..487
        float PrevNearZ;                 // 488..491
        float Pad2;                      // 492..495
    };
    static_assert(sizeof(FCameraMatricesGPU) == 496, "FCameraMatricesGPU must be 496 bytes");
}

bool FGPUDrivenVisibilityPass::GForceDisableMeshShader = false;

FGPUDrivenVisibilityPass::FGPUDrivenVisibilityPass()
{
    Desc.TypeName = "GPUDrivenVisibilityPass";
    Desc.StageId = "Visibility";
    Desc.DisplayName = LOCTEXT("Pass_GPUDrivenVis", "可见性阶段: GPU 驱动 (Hi-Z)");
    Desc.Category = LOCTEXT("Cat_Visibility", "可见性");
    Desc.BriefDescription = LOCTEXT("Pass_GPUDrivenVis_Brief",
        "基于 FGPUScene 的两遍 Hi-Z 遮挡剔除与间接绘制，硬/软光栅通过 64-bit atomicMax 统一写入 VisBuffer64 (depth32f + clusterID + triangleID)，随后经解析重心坐标与导数 Resolve 生成标准 G-Buffer。");
    Desc.Inputs = {
        { "GPUScene", LOCTEXT("Pin_GPUScene", "GPU 场景缓冲"), LOCTEXT("Pin_GPUScene_D", "全局实例/几何/材质 SSBO"), EPassPinDirection::Input, EPassResourceKind::Buffer }
    };
    Desc.Outputs = {
        { "GBuffer_AlbedoMetallic",  LOCTEXT("Pin_GBuffer_AlbedoMetallic", "基础色/金属度 (AlbedoMetallic)"), LOCTEXT("Pin_GBA_D", "RGB=基础色, A=金属度"), EPassPinDirection::Output, EPassResourceKind::Texture2D, EPixelFormat::R8G8B8A8_UNORM },
        { "GBuffer_NormalRoughness", LOCTEXT("Pin_GBuffer_NormalRoughness", "法线/粗糙度/清漆 (NormalRoughness)"), LOCTEXT("Pin_GBB_D", "RG=八面体法线, B=粗糙度, A=着色模型/清漆"), EPassPinDirection::Output, EPassResourceKind::Texture2D, EPixelFormat::R16G16B16A16_UNORM },
        { "GBuffer_EmissiveAO",      LOCTEXT("Pin_GBuffer_EmissiveAO", "自发光/AO (EmissiveAO)"), LOCTEXT("Pin_GBC_D", "RGB=HDR 自发光, A=AO"), EPassPinDirection::Output, EPassResourceKind::Texture2D, EPixelFormat::R16G16B16A16_SFLOAT },
        { "SceneDepth",   LOCTEXT("Pin_Depth", "场景深度 (D32F)"),        LOCTEXT("Pin_Depth_D", "反向 Z 硬件深度缓冲"), EPassPinDirection::Output, EPassResourceKind::Texture2D, EPixelFormat::D32_SFLOAT },
        { "MotionVector", LOCTEXT("Pin_MV", "运动向量"),                  LOCTEXT("Pin_MV_D", "屏幕空间速度场"), EPassPinDirection::Output, EPassResourceKind::Texture2D, EPixelFormat::R16G16_SFLOAT },
        { "HiZPyramid",   LOCTEXT("Pin_HiZ", "Hi-Z 深度金字塔"),          LOCTEXT("Pin_HiZ_D", "反向 Z 最小深度金字塔"), EPassPinDirection::Output, EPassResourceKind::Texture2D, EPixelFormat::R32_SFLOAT }
    };
    Desc.PrivateResources = {
        { "HiZTextures[2]",  LOCTEXT("Res_HiZ", "双缓冲 Hi-Z 金字塔"), EPassResourceKind::Texture2D, "R32F 最多 8 级 Mip", 0, 5 * 1024 * 1024, true },
        { "IndirectBuffers", LOCTEXT("Res_Ind", "剔除与间接绘制缓冲"), EPassResourceKind::Buffer, "Args/Count/Occluded", 0, 256 * 1024, true }
    };
}

FPassMemoryFootprint FGPUDrivenVisibilityPass::GetMemoryFootprint(const FIntPoint& ViewportSize) const
{
    const uint64 Pixels = static_cast<uint64>(ViewportSize.X) * static_cast<uint64>(ViewportSize.Y);
    const uint64 HiZBytes = (Pixels / 4) * 4 * 4 / 3 * 2; // 2 ping-pong half-res R32F mip chains
    FPassMemoryFootprint FP;
    FP.CpuPersistentBytes = 0;
    FP.GpuPersistentBytes = HiZBytes + 256 * 1024;
    // GBuffer(24B/px) + unified 64-bit VisBuffer64 (8B/px) = 32 B/pixel
    FP.GpuTransientEstBytes = Pixels * 32;
    return FP;
}

bool FGPUDrivenVisibilityPass::Initialize(FDynamicRHI& RHI)
{
    NearestClampSampler = RHI.CreateSampler({ ESamplerFilter::Nearest, ESamplerAddressMode::ClampToEdge, 1.0f, 0.0f });
    LinearRepeatSampler = RHI.CreateSampler({ ESamplerFilter::Linear, ESamplerAddressMode::Repeat, 8.0f, 0.0f });
    BiasedLinearRepeatSamplers[0] = LinearRepeatSampler;

    auto& SCM = FShaderCompilerManager::Get();

    const auto InstCullOut   = SCM.CompileShader({ "/Features/Visibility/GPUDriven/HierarchyCull.usf", "InstanceCullCS",      EShaderFrequency::Compute });
    const auto P2InstCullOut = SCM.CompileShader({ "/Features/Visibility/GPUDriven/HierarchyCull.usf", "Phase2InstanceCullCS",EShaderFrequency::Compute });
    const auto BuildArgsOut  = SCM.CompileShader({ "/Features/Visibility/GPUDriven/HierarchyCull.usf", "BuildDispatchArgsCS", EShaderFrequency::Compute });
    const auto HierCullOut   = SCM.CompileShader({ "/Features/Visibility/GPUDriven/HierarchyCull.usf", "HierarchyCullCS",     EShaderFrequency::Compute });
    const auto InitPQOut     = SCM.CompileShader({ "/Features/Visibility/GPUDriven/HierarchyCull.usf", "InitPersistentHierarchyQueueCS", EShaderFrequency::Compute });
    const auto PersHierOut   = SCM.CompileShader({ "/Features/Visibility/GPUDriven/HierarchyCull.usf", "PersistentHierarchyCullCS",      EShaderFrequency::Compute });
    const auto P1ClusterOut  = SCM.CompileShader({ "/Features/Visibility/GPUDriven/HierarchyCull.usf", "Phase1ClusterCullCS", EShaderFrequency::Compute });
    const auto P2ClusterOut  = SCM.CompileShader({ "/Features/Visibility/GPUDriven/HierarchyCull.usf", "Phase2ClusterCullCS", EShaderFrequency::Compute });
    const auto HiZ0Out  = SCM.CompileShader({ "/Features/Visibility/GPUDriven/HiZBuild.usf", "HiZMip0CS", EShaderFrequency::Compute });
    const auto HiZDOut  = SCM.CompileShader({ "/Features/Visibility/GPUDriven/HiZBuild.usf", "HiZDownsampleCS", EShaderFrequency::Compute });
    const auto HiZTailOut = SCM.CompileShader({ "/Features/Visibility/GPUDriven/HiZBuild.usf", "HiZSpdTailCS", EShaderFrequency::Compute });
    const auto ResVSOut  = SCM.CompileShader({ "/Features/Visibility/GPUDriven/VisibilityResolve.usf", "MainVS", EShaderFrequency::Vertex });
    const auto ResPSOut  = SCM.CompileShader({ "/Features/Visibility/GPUDriven/VisibilityResolve.usf", "MainPS", EShaderFrequency::Pixel });

    if (!InstCullOut.bSuccess || !BuildArgsOut.bSuccess || !HierCullOut.bSuccess || !P1ClusterOut.bSuccess || !P2ClusterOut.bSuccess ||
        !HiZ0Out.bSuccess || !HiZDOut.bSuccess || !HiZTailOut.bSuccess ||
        !ResVSOut.bSuccess || !ResPSOut.bSuccess)
    {
        return false;
    }

    InstanceCullPSO      = RHI.CreateComputePipelineState(RHI.CreateShader(EShaderFrequency::Compute, InstCullOut.SpirvBytes,  "InstanceCullCS",      "GPUDriven_InstanceCullCS"),      "GPUDriven_InstanceCullPSO");
    if (P2InstCullOut.bSuccess)
    {
        Phase2InstanceCullPSO = RHI.CreateComputePipelineState(RHI.CreateShader(EShaderFrequency::Compute, P2InstCullOut.SpirvBytes, "Phase2InstanceCullCS", "GPUDriven_P2InstCullCS"), "GPUDriven_P2InstCullPSO");
    }
    BuildDispatchArgsPSO = RHI.CreateComputePipelineState(RHI.CreateShader(EShaderFrequency::Compute, BuildArgsOut.SpirvBytes, "BuildDispatchArgsCS", "GPUDriven_BuildDispatchArgsCS"), "GPUDriven_BuildDispatchArgsPSO");
    HierarchyCullPSO     = RHI.CreateComputePipelineState(RHI.CreateShader(EShaderFrequency::Compute, HierCullOut.SpirvBytes,  "HierarchyCullCS",     "GPUDriven_HierarchyCullCS"),     "GPUDriven_HierarchyCullPSO");
    if (InitPQOut.bSuccess && PersHierOut.bSuccess)
    {
        InitPersistentQueuePSO     = RHI.CreateComputePipelineState(RHI.CreateShader(EShaderFrequency::Compute, InitPQOut.SpirvBytes,   "InitPersistentHierarchyQueueCS", "GPUDriven_InitPQCS"),   "GPUDriven_InitPQPSO");
        PersistentHierarchyCullPSO = RHI.CreateComputePipelineState(RHI.CreateShader(EShaderFrequency::Compute, PersHierOut.SpirvBytes, "PersistentHierarchyCullCS",      "GPUDriven_PersHierCS"), "GPUDriven_PersHierPSO");
    }
    Phase1ClusterCullPSO = RHI.CreateComputePipelineState(RHI.CreateShader(EShaderFrequency::Compute, P1ClusterOut.SpirvBytes, "Phase1ClusterCullCS", "GPUDriven_Phase1ClusterCullCS"), "GPUDriven_Phase1ClusterCullPSO");
    Phase2ClusterCullPSO = RHI.CreateComputePipelineState(RHI.CreateShader(EShaderFrequency::Compute, P2ClusterOut.SpirvBytes, "Phase2ClusterCullCS", "GPUDriven_Phase2ClusterCullCS"), "GPUDriven_Phase2ClusterCullPSO");
    HiZMip0PSO       = RHI.CreateComputePipelineState(RHI.CreateShader(EShaderFrequency::Compute, HiZ0Out.SpirvBytes,    "HiZMip0CS",       "GPUDriven_HiZMip0CS"),    "GPUDriven_HiZMip0PSO");
    HiZDownsamplePSO = RHI.CreateComputePipelineState(RHI.CreateShader(EShaderFrequency::Compute, HiZDOut.SpirvBytes,    "HiZDownsampleCS", "GPUDriven_HiZDownCS"),    "GPUDriven_HiZDownPSO");
    HiZSpdTailPSO    = RHI.CreateComputePipelineState(RHI.CreateShader(EShaderFrequency::Compute, HiZTailOut.SpirvBytes, "HiZSpdTailCS",    "GPUDriven_HiZSpdTailCS"), "GPUDriven_HiZSpdTailPSO");

    {
        auto VS = RHI.CreateShader(EShaderFrequency::Vertex, ResVSOut.SpirvBytes, "MainVS", "GPUDriven_VisResolve_VS");
        auto PS = RHI.CreateShader(EShaderFrequency::Pixel,  ResPSOut.SpirvBytes, "MainPS", "GPUDriven_VisResolve_PS");

        FRHIGraphicsPipelineDesc PDesc;
        PDesc.VertexShader = VS;
        PDesc.PixelShader = PS;
        PDesc.ColorAttachmentFormats = {
            EPixelFormat::R8G8B8A8_UNORM,      // GBufferA
            EPixelFormat::R16G16B16A16_UNORM,  // GBufferB
            EPixelFormat::R16G16B16A16_SFLOAT, // GBufferC
            EPixelFormat::R16G16_SFLOAT        // MotionVector
        };
        PDesc.DepthAttachmentFormat = EPixelFormat::D32_SFLOAT;
        PDesc.CullMode = ECullMode::None;
        PDesc.bDepthTestEnable = false;
        PDesc.bDepthWriteEnable = true;
        PDesc.DebugName = "GPUDriven_VisResolvePSO";
        VisResolvePSO = RHI.CreateGraphicsPipelineState(PDesc);

        const auto SWDepthPSOut = SCM.CompileShader({ "/Features/Visibility/GPUDriven/VisibilityResolve.usf", "SWDepthOnlyPS", EShaderFrequency::Pixel });
        if (SWDepthPSOut.bSuccess)
        {
            FRHIGraphicsPipelineDesc DDesc;
            DDesc.VertexShader = VS;
            DDesc.PixelShader  = RHI.CreateShader(EShaderFrequency::Pixel, SWDepthPSOut.SpirvBytes, "SWDepthOnlyPS", "GPUDriven_SWDepthOnly_PS");
            DDesc.DepthAttachmentFormat = EPixelFormat::D32_SFLOAT;
            DDesc.CullMode = ECullMode::None;
            DDesc.bDepthTestEnable  = true;
            DDesc.bDepthWriteEnable = true;
            DDesc.DepthCompareOp    = ECompareOp::Greater;
            DDesc.DebugName = "GPUDriven_SWDepthCommitPSO";
            SWDepthCommitPSO = RHI.CreateGraphicsPipelineState(DDesc);
        }
    }

    // Compile UE 5.9 8x8 Tile Substrate Material Binning Compute VisibilityResolve PSOs
    {
        const auto TileClsOut = SCM.CompileShader({ "/Features/Visibility/GPUDriven/VisibilityTileClassify.usf", "ClassifyVisibilityTilesCS", EShaderFrequency::Compute });
        const auto TileArgOut = SCM.CompileShader({ "/Features/Visibility/GPUDriven/VisibilityTileClassify.usf", "BuildVisTileDispatchArgsCS", EShaderFrequency::Compute });
        const auto TileSrtOut = SCM.CompileShader({ "/Features/Visibility/GPUDriven/VisibilityTileClassify.usf", "RadixSortVisibilityTilesCS", EShaderFrequency::Compute });
        if (TileSrtOut.bSuccess)
        {
            VisTileRadixSortPSO = RHI.CreateComputePipelineState(RHI.CreateShader(EShaderFrequency::Compute, TileSrtOut.SpirvBytes, "RadixSortVisibilityTilesCS", "GPUDriven_TileRadixSortCS"), "GPUDriven_TileRadixSortPSO");
        }
        const auto TileSmpOut = SCM.CompileShader({ "/Features/Visibility/GPUDriven/VisibilityTileClassify.usf", "ResolveSimpleTileCS", EShaderFrequency::Compute });
        const auto TileCmpOut = SCM.CompileShader({ "/Features/Visibility/GPUDriven/VisibilityTileClassify.usf", "ResolveComplexSubstrateTileCS", EShaderFrequency::Compute });
        if (TileClsOut.bSuccess && TileArgOut.bSuccess && TileSmpOut.bSuccess && TileCmpOut.bSuccess)
        {
            VisTileClassifyPSO    = RHI.CreateComputePipelineState(RHI.CreateShader(EShaderFrequency::Compute, TileClsOut.SpirvBytes, "ClassifyVisibilityTilesCS",     "GPUDriven_TileClassifyCS"), "GPUDriven_TileClassifyPSO");
            BuildVisTileArgsPSO   = RHI.CreateComputePipelineState(RHI.CreateShader(EShaderFrequency::Compute, TileArgOut.SpirvBytes, "BuildVisTileDispatchArgsCS",    "GPUDriven_TileArgsCS"),     "GPUDriven_TileArgsPSO");
            ResolveSimpleTilePSO  = RHI.CreateComputePipelineState(RHI.CreateShader(EShaderFrequency::Compute, TileSmpOut.SpirvBytes, "ResolveSimpleTileCS",           "GPUDriven_SimpleTileCS"),   "GPUDriven_SimpleTilePSO");
            ResolveComplexTilePSO = RHI.CreateComputePipelineState(RHI.CreateShader(EShaderFrequency::Compute, TileCmpOut.SpirvBytes, "ResolveComplexSubstrateTileCS", "GPUDriven_ComplexTileCS"),  "GPUDriven_ComplexTilePSO");
        }
    }

    const uint32 ZeroCull[4]{};
    for (uint32 i = 0; i < GMaxFramesInFlight; ++i)
    {
        CameraMatrixBuffers[i] = RHI.CreateBuffer(
            { sizeof(FCameraMatricesGPU), sizeof(FCameraMatricesGPU),
              EBufferUsageFlags::StorageBuffer | EBufferUsageFlags::CpuVisible,
              FString("GPUDriven_CameraMatrices_") + std::to_string(i) });

        MultiViewShadowUniformBuffers[i] = RHI.CreateBuffer(
            { sizeof(FMultiViewShadowCullUniformGPU), 16,
              EBufferUsageFlags::StorageBuffer | EBufferUsageFlags::CpuVisible,
              FString("GPUDriven_MultiViewVSMUniform_") + std::to_string(i) });

        CullReadbackBuffers[i] = RHI.CreateBuffer(
            { sizeof(ZeroCull), 4,
              EBufferUsageFlags::TransferDst | EBufferUsageFlags::CpuVisible,
              FString("GPUDriven_CullReadback_") + std::to_string(i) },
            ZeroCull);
        ReadbackSlotTotal[i] = 0;
        bReadbackSlotReady[i] = false;
    }
    bHasCullStats.store(false, std::memory_order_release);

    EnsureCullBuffers(RHI, 64);

    bUnifiedVisBuffer64 = RHI.GetCapabilities().bBufferInt64Atomics;

    // M21-4: Compile MeshTaskArgs + Compute Triangle Compaction fallback
    const auto BuildTaskArgsOut = SCM.CompileShader({ "/Features/Visibility/GPUDriven/TriangleCompact.usf", "BuildMeshTaskArgsCS", EShaderFrequency::Compute });
    const auto BuildCompactArgsOut = SCM.CompileShader({ "/Features/Visibility/GPUDriven/TriangleCompact.usf", "BuildCompactDispatchArgsCS", EShaderFrequency::Compute });
    const auto CompactTrisOut   = SCM.CompileShader({ "/Features/Visibility/GPUDriven/TriangleCompact.usf", "CompactTrianglesCS", EShaderFrequency::Compute });
    FShaderCompileRequest CompactVSReq{ "/Features/Visibility/GPUDriven/TriangleCompact.usf", "CompactVisRasterVS", EShaderFrequency::Vertex };
    FShaderCompileRequest CompactOpaqueVSReq{ "/Features/Visibility/GPUDriven/TriangleCompact.usf", "CompactVisRasterOpaqueVS", EShaderFrequency::Vertex };
    FShaderCompileRequest CompactPSReq{ "/Features/Visibility/GPUDriven/TriangleCompact.usf", bUnifiedVisBuffer64 ? "CompactVisRasterPS" : "CompactVisRasterPS_R32", EShaderFrequency::Pixel };
    FShaderCompileRequest CompactOpaquePSReq{ "/Features/Visibility/GPUDriven/TriangleCompact.usf", bUnifiedVisBuffer64 ? "CompactVisRasterOpaquePS" : "CompactVisRasterOpaquePS_R32", EShaderFrequency::Pixel };
    const auto CompactVSOut       = SCM.CompileShader(CompactVSReq);
    const auto CompactOpaqueVSOut = SCM.CompileShader(CompactOpaqueVSReq);
    const auto CompactPSOut       = SCM.CompileShader(CompactPSReq);
    const auto CompactOpaquePSOut = SCM.CompileShader(CompactOpaquePSReq);
    if (BuildTaskArgsOut.bSuccess && BuildCompactArgsOut.bSuccess && CompactTrisOut.bSuccess && CompactVSOut.bSuccess && CompactPSOut.bSuccess)
    {
        BuildMeshTaskArgsPSO = RHI.CreateComputePipelineState(RHI.CreateShader(EShaderFrequency::Compute, BuildTaskArgsOut.SpirvBytes, "BuildMeshTaskArgsCS", "GPUDriven_BuildMeshTaskArgsCS"), "GPUDriven_BuildMeshTaskArgsPSO");
        BuildCompactDispatchArgsPSO = RHI.CreateComputePipelineState(RHI.CreateShader(EShaderFrequency::Compute, BuildCompactArgsOut.SpirvBytes, "BuildCompactDispatchArgsCS", "GPUDriven_BuildCompactDispatchArgsCS"), "GPUDriven_BuildCompactDispatchArgsPSO");
        CompactTrianglesPSO  = RHI.CreateComputePipelineState(RHI.CreateShader(EShaderFrequency::Compute, CompactTrisOut.SpirvBytes,   "CompactTrianglesCS",  "GPUDriven_CompactTrisCS"),       "GPUDriven_CompactTrisPSO");

        auto SharedCompactVS = RHI.CreateShader(EShaderFrequency::Vertex, CompactVSOut.SpirvBytes, "CompactVisRasterVS", "GPUDriven_CompactVis_VS");
        FRHIGraphicsPipelineDesc CDesc;
        CDesc.VertexShader = SharedCompactVS;
        CDesc.PixelShader  = RHI.CreateShader(EShaderFrequency::Pixel, CompactPSOut.SpirvBytes, CompactPSReq.EntryPoint.c_str(), "GPUDriven_CompactVis_PS");
        CDesc.ColorAttachmentFormats = bUnifiedVisBuffer64 ? TArray<EPixelFormat>{} : TArray<EPixelFormat>{ EPixelFormat::R32_UINT };
        CDesc.DepthAttachmentFormat = EPixelFormat::D32_SFLOAT;
        CDesc.CullMode = ECullMode::Back;
        CDesc.bFrontCounterClockwise = false;
        CDesc.bDepthTestEnable = true;
        CDesc.bDepthWriteEnable = true;
        CDesc.DepthCompareOp = ECompareOp::Greater;
        CDesc.DebugName = "GPUDriven_CompactVisRasterPSO";
        CompactVisRasterPSO = RHI.CreateGraphicsPipelineState(CDesc);

        if (CompactOpaquePSOut.bSuccess)
        {
            FRHIGraphicsPipelineDesc CODesc = CDesc;
            if (CompactOpaqueVSOut.bSuccess)
            {
                CODesc.VertexShader = RHI.CreateShader(EShaderFrequency::Vertex, CompactOpaqueVSOut.SpirvBytes, "CompactVisRasterOpaqueVS", "GPUDriven_CompactVis_OpaqueVS");
            }
            CODesc.PixelShader = RHI.CreateShader(EShaderFrequency::Pixel, CompactOpaquePSOut.SpirvBytes, CompactOpaquePSReq.EntryPoint.c_str(), "GPUDriven_CompactVis_OpaquePS");
            CODesc.DebugName = "GPUDriven_CompactVisRasterOpaquePSO";
            CompactVisRasterOpaquePSO = RHI.CreateGraphicsPipelineState(CODesc);
        }
    }

    // Compile 2-bucket Task + Mesh Shader pipeline (Opaque Early-Z PSO + Masked/Dithered PSO)
    bUseMeshShaderPath = false;
    if (RHI.GetCapabilities().bMeshShader && !GForceDisableMeshShader && BuildMeshTaskArgsPSO)
    {
        const char* OpaquePSEntry = bUnifiedVisBuffer64 ? "MainOpaquePS" : "MainOpaquePS_R32";
        const char* MaskedPSEntry = bUnifiedVisBuffer64 ? "MainPS"       : "MainPS_R32";
        const auto MeshOpaqueASOut = SCM.CompileShader({ "/Features/Visibility/GPUDriven/VisibilityMeshShader.usf", "MainOpaqueAS", EShaderFrequency::Task });
        const auto MeshMaskedASOut = SCM.CompileShader({ "/Features/Visibility/GPUDriven/VisibilityMeshShader.usf", "MainMaskedAS", EShaderFrequency::Task });
        const auto MeshMSOut       = SCM.CompileShader({ "/Features/Visibility/GPUDriven/VisibilityMeshShader.usf", "MainMS",       EShaderFrequency::Mesh });
        const auto MeshOpaquePSOut = SCM.CompileShader({ "/Features/Visibility/GPUDriven/VisibilityMeshShader.usf", OpaquePSEntry,  EShaderFrequency::Pixel });
        const auto MeshPSOut       = SCM.CompileShader({ "/Features/Visibility/GPUDriven/VisibilityMeshShader.usf", MaskedPSEntry,  EShaderFrequency::Pixel });
        if (MeshOpaqueASOut.bSuccess && MeshMaskedASOut.bSuccess && MeshMSOut.bSuccess && MeshOpaquePSOut.bSuccess && MeshPSOut.bSuccess)
        {
            auto SharedMS = RHI.CreateShader(EShaderFrequency::Mesh, MeshMSOut.SpirvBytes, "MainMS", "GPUDriven_VisMesh_MS");

            FRHIGraphicsPipelineDesc OpaqueDesc;
            OpaqueDesc.TaskShader  = RHI.CreateShader(EShaderFrequency::Task,  MeshOpaqueASOut.SpirvBytes, "MainOpaqueAS", "GPUDriven_VisMesh_OpaqueAS");
            OpaqueDesc.MeshShader  = SharedMS;
            OpaqueDesc.PixelShader = RHI.CreateShader(EShaderFrequency::Pixel, MeshOpaquePSOut.SpirvBytes, OpaquePSEntry,  "GPUDriven_VisMesh_OpaquePS");
            OpaqueDesc.ColorAttachmentFormats = bUnifiedVisBuffer64 ? TArray<EPixelFormat>{} : TArray<EPixelFormat>{ EPixelFormat::R32_UINT };
            OpaqueDesc.DepthAttachmentFormat = EPixelFormat::D32_SFLOAT;
            OpaqueDesc.CullMode = ECullMode::Back;
            OpaqueDesc.bFrontCounterClockwise = false;
            OpaqueDesc.bDepthTestEnable = true;
            OpaqueDesc.bDepthWriteEnable = true;
            OpaqueDesc.DepthCompareOp = ECompareOp::Greater;
            OpaqueDesc.DebugName = "GPUDriven_VisMeshOpaquePSO";
            VisMeshOpaquePSO = RHI.CreateGraphicsPipelineState(OpaqueDesc);

            FRHIGraphicsPipelineDesc MaskedDesc = OpaqueDesc;
            MaskedDesc.TaskShader  = RHI.CreateShader(EShaderFrequency::Task,  MeshMaskedASOut.SpirvBytes, "MainMaskedAS", "GPUDriven_VisMesh_MaskedAS");
            MaskedDesc.PixelShader = RHI.CreateShader(EShaderFrequency::Pixel, MeshPSOut.SpirvBytes,       MaskedPSEntry,  "GPUDriven_VisMesh_MaskedPS");
            MaskedDesc.DebugName = "GPUDriven_VisMeshMaskedPSO";
            VisMeshPSO = RHI.CreateGraphicsPipelineState(MaskedDesc);

            if (VisMeshOpaquePSO && VisMeshPSO)
            {
                bUseMeshShaderPath = true;
            }
        }
    }

    // Compile Nanite Compute Software Rasterizer (requires Vulkan 1.2 shaderBufferInt64Atomics)
    bUseNaniteSWRaster = false;
    if (RHI.GetCapabilities().bBufferInt64Atomics)
    {
        const auto SWOut = SCM.CompileShader({ "/Features/Visibility/GPUDriven/NaniteSWRaster.usf", "MainCS", EShaderFrequency::Compute });
        if (SWOut.bSuccess)
        {
            NaniteSWRasterPSO = RHI.CreateComputePipelineState(
                RHI.CreateShader(EShaderFrequency::Compute, SWOut.SpirvBytes, "MainCS", "Nanite_SWRasterCS"),
                "Nanite_SWRasterPSO");
            bUseNaniteSWRaster = (NaniteSWRasterPSO != nullptr);
        }
    }

    const auto VisDbgOut = SCM.CompileShader({ "/Features/Visibility/GPUDriven/VisibilityDebugExport.usf", "MainCS", EShaderFrequency::Compute });
    if (VisDbgOut.bSuccess)
    {
        VisDebugExportPSO = RHI.CreateComputePipelineState(
            RHI.CreateShader(EShaderFrequency::Compute, VisDbgOut.SpirvBytes, "MainCS", "GPUDriven_VisDebugExportCS"),
            "GPUDriven_VisDebugExportPSO");
    }

    UNICORN_LOG(LogRDG, Display, "GPUDriven 可见性光栅化路径: %s (UnifiedVis64=%d, HardwareMeshShader=%d, NaniteSWRaster=%d, ForceDisable=%d)",
        bUseMeshShaderPath ? "VK_EXT_mesh_shader (Task+Mesh)" : "Compute Triangle Compaction + Single DrawIndirect",
        bUnifiedVisBuffer64 ? 1 : 0,
        RHI.GetCapabilities().bMeshShader ? 1 : 0,
        bUseNaniteSWRaster ? 1 : 0,
        GForceDisableMeshShader ? 1 : 0);

    return InstanceCullPSO && BuildDispatchArgsPSO && HierarchyCullPSO && Phase1ClusterCullPSO && Phase2ClusterCullPSO &&
           HiZMip0PSO && HiZDownsamplePSO && HiZSpdTailPSO && VisResolvePSO &&
           CompactTrianglesPSO && CompactVisRasterPSO && CameraMatrixBuffers[0];
}

FGPUCullStats FGPUDrivenVisibilityPass::GetLastCullStats() const
{
    FGPUCullStats Out;
    if (!bHasCullStats.load(std::memory_order_acquire))
    {
        return Out;
    }
    Out.TotalClusters         = LastTotalClusters.load(std::memory_order_relaxed);
    Out.Phase1VisibleClusters = LastPhase1Visible.load(std::memory_order_relaxed);
    Out.Phase2VisibleClusters = LastPhase2Visible.load(std::memory_order_relaxed);
    Out.VisibleClusters       = std::min(Out.TotalClusters, Out.Phase1VisibleClusters + Out.Phase2VisibleClusters);
    Out.CulledClusters        = (Out.TotalClusters > Out.VisibleClusters) ? (Out.TotalClusters - Out.VisibleClusters) : 0u;
    Out.bValid                = (Out.TotalClusters > 0);
    return Out;
}

void FGPUDrivenVisibilityPass::ReleaseHiZResources()
{
    HiZTextures[0].reset();
    HiZTextures[1].reset();
    HiZWidth = 0;
    HiZHeight = 0;
    HiZMipCount = 0;
    HiZReadIdx = 0;
    bHasPrevHiZ = false;
    bHiZInitialized[0] = false;
    bHiZInitialized[1] = false;
    CachedViewportSize = { 0, 0 };
}

void FGPUDrivenVisibilityPass::Shutdown()
{
    ReleaseHiZResources();
    DrawArgsBuffer.reset();
    DrawCountBuffer.reset();
    MeshTaskArgsBuffer.reset();
    CompactDispatchArgsBuffer.reset();
    CompactedIndexBuffer.reset();
    CompactedMetaBuffer.reset();
    CompactedDrawArgsBuffer.reset();
    CompactedTriCapacity = 0;
    OccludedListBuffer.reset();
    OccludedCountBuffer.reset();
    CandidateNodeQueueBuffers[0].reset();
    CandidateNodeQueueBuffers[1].reset();
    CandidateNodeCountBuffers[0].reset();
    CandidateNodeCountBuffers[1].reset();
    CandidateClusterBuffer.reset();
    CandidateClusterCountBuffer.reset();
    IndirectDispatchArgsBuffer.reset();
    VisibleClustersBuffer.reset();
    VisibleClusterCountBuffer.reset();
    SWClusterListBuffer.reset();
    SWClusterCountBuffer.reset();
    SWDispatchArgsBuffer.reset();
    VisBuffer64.reset();
    VisBuffer64Width = 0;
    VisBuffer64Height = 0;
    HierarchyQueueCapacity = 0;
    for (uint32 i = 0; i < GMaxFramesInFlight; ++i)
    {
        MultiViewShadowUniformBuffers[i].reset();
        CameraMatrixBuffers[i].reset();
        CullReadbackBuffers[i].reset();
        ReadbackSlotTotal[i] = 0;
        bReadbackSlotReady[i] = false;
    }
    bHasCullStats.store(false, std::memory_order_release);
    BufferInstanceCapacity = 0;

    SortedSimpleTileListBuffer.reset();
    SortedComplexTileListBuffer.reset();
    SimpleTileListBuffer.reset();
    ComplexTileListBuffer.reset();
    TileBinCountersBuffer.reset();
    TileBinIndirectArgsBuffer.reset();
    TileBinCapacity = 0;
    VisDebugExportPSO.reset();
    ResolveComplexTilePSO.reset();
    ResolveSimpleTilePSO.reset();
    VisTileRadixSortPSO.reset();
    BuildVisTileArgsPSO.reset();
    VisTileClassifyPSO.reset();
    SWDepthCommitPSO.reset();
    VisResolvePSO.reset();
    CompactVisRasterOpaquePSO.reset();
    CompactVisRasterPSO.reset();
    VisMeshOpaquePSO.reset();
    VisMeshPSO.reset();
    CompactTrianglesPSO.reset();
    NaniteMergeSWPSO.reset();
    NaniteSWRasterPSO.reset();
    BuildCompactDispatchArgsPSO.reset();
    BuildMeshTaskArgsPSO.reset();
    HiZSpdTailPSO.reset();
    HiZDownsamplePSO.reset();
    HiZMip0PSO.reset();
    Phase2ClusterCullPSO.reset();
    Phase1ClusterCullPSO.reset();
    VSMShadowClusterCountBuffer.reset();
    VSMShadowClusterBuffer.reset();
    PersistentQueueStateBuffer.reset();
    PersistentHierarchyCullPSO.reset();
    InitPersistentQueuePSO.reset();
    HierarchyCullPSO.reset();
    BuildDispatchArgsPSO.reset();
    OccludedInstanceListBuffer.reset();
    OccludedInstanceCountBuffer.reset();
    Phase2InstanceCullPSO.reset();
    InstanceCullPSO.reset();
    for (uint32 i = 0; i < MaxMipBiasSteps; ++i)
    {
        BiasedLinearRepeatSamplers[i].reset();
    }
    NearestClampSampler.reset();
    LinearRepeatSampler.reset();
}

FRHISamplerRef FGPUDrivenVisibilityPass::GetMaterialLinearSampler(float MipLodBias)
{
    if (MipLodBias >= -0.05f || !GDynamicRHI)
    {
        return LinearRepeatSampler;
    }
    const float Clamped = std::clamp(-MipLodBias, 0.0f, 3.0f);
    const uint32 Step = std::min(MaxMipBiasSteps - 1u, static_cast<uint32>(std::round(Clamped * 4.0f)));
    if (Step == 0u)
    {
        return LinearRepeatSampler;
    }
    if (!BiasedLinearRepeatSamplers[Step])
    {
        const float QuantizedBias = -0.25f * static_cast<float>(Step);
        BiasedLinearRepeatSamplers[Step] = GDynamicRHI->CreateSampler(
            { ESamplerFilter::Linear, ESamplerAddressMode::Repeat, 8.0f, QuantizedBias });
    }
    return BiasedLinearRepeatSamplers[Step] ? BiasedLinearRepeatSamplers[Step] : LinearRepeatSampler;
}

bool FGPUDrivenVisibilityPass::EnsureHiZResources(FDynamicRHI& RHI, uint32 ViewportW, uint32 ViewportH)
{
    if (HiZTextures[0] && HiZTextures[1] &&
        CachedViewportSize.X == static_cast<int32>(ViewportW) &&
        CachedViewportSize.Y == static_cast<int32>(ViewportH))
    {
        return true;
    }

    ReleaseHiZResources();

    HiZWidth = std::max(1u, ViewportW / 2);
    HiZHeight = std::max(1u, ViewportH / 2);
    const uint32 MaxDim = std::max(HiZWidth, HiZHeight);
    HiZMipCount = std::min(12u, 1u + static_cast<uint32>(std::floor(std::log2(static_cast<double>(MaxDim)))));

    for (uint32 i = 0; i < 2; ++i)
    {
        FRHITextureDesc D;
        D.Width = HiZWidth;
        D.Height = HiZHeight;
        D.Depth = 1;
        D.MipLevels = HiZMipCount;
        D.Format = EPixelFormat::R32_SFLOAT;
        D.Usage = ETextureUsageFlags::Sampled | ETextureUsageFlags::Storage;
        D.DebugName = (i == 0) ? "HiZPyramid_0" : "HiZPyramid_1";
        HiZTextures[i] = RHI.CreateTexture2D(D);
    }

    CachedViewportSize = { static_cast<int32>(ViewportW), static_cast<int32>(ViewportH) };
    HiZReadIdx = 0;
    bHasPrevHiZ = false;
    return HiZTextures[0] && HiZTextures[1];
}

void FGPUDrivenVisibilityPass::EnsureCullBuffers(FDynamicRHI& RHI, uint32 RequiredInstances)
{
    if (BufferInstanceCapacity >= RequiredInstances && DrawArgsBuffer && DrawCountBuffer &&
        OccludedListBuffer && OccludedCountBuffer && CandidateNodeQueueBuffers[0] &&
        CandidateNodeQueueBuffers[1] && CandidateClusterBuffer && IndirectDispatchArgsBuffer)
    {
        return;
    }

    const uint32 NewCap = std::max(64u, std::max(RequiredInstances, BufferInstanceCapacity * 2));
    DrawArgsBuffer = RHI.CreateBuffer(
        { NewCap * sizeof(uint32), sizeof(uint32),
          EBufferUsageFlags::StorageBuffer | EBufferUsageFlags::IndirectBuffer,
          "GPUDriven_VisibleList" });

    DrawCountBuffer = RHI.CreateBuffer(
        { 16, 4,
          EBufferUsageFlags::StorageBuffer | EBufferUsageFlags::IndirectBuffer | EBufferUsageFlags::TransferSrc,
          "GPUDriven_DrawCount" });

    if (!MeshTaskArgsBuffer)
    {
        MeshTaskArgsBuffer = RHI.CreateBuffer(
            { sizeof(FGPUDrawMeshTasksIndirectCommand), sizeof(FGPUDrawMeshTasksIndirectCommand),
              EBufferUsageFlags::StorageBuffer | EBufferUsageFlags::IndirectBuffer,
              "GPUDriven_MeshTaskArgs" });
    }
    if (!CompactDispatchArgsBuffer)
    {
        CompactDispatchArgsBuffer = RHI.CreateBuffer(
            { sizeof(FGPUDrawMeshTasksIndirectCommand), sizeof(FGPUDrawMeshTasksIndirectCommand),
              EBufferUsageFlags::StorageBuffer | EBufferUsageFlags::IndirectBuffer,
              "GPUDriven_CompactDispatchArgs" });
    }
    if (!CompactedDrawArgsBuffer)
    {
        CompactedDrawArgsBuffer = RHI.CreateBuffer(
            { 16, 4,
              EBufferUsageFlags::StorageBuffer | EBufferUsageFlags::IndirectBuffer,
              "GPUDriven_CompactedDrawArgs" });
    }
    const uint32 ReqTris = std::max(65536u, NewCap * 128u);
    if (!CompactedIndexBuffer || CompactedTriCapacity < ReqTris)
    {
        CompactedTriCapacity = std::min(ReqTris, 2000000u);
        CompactedIndexBuffer = RHI.CreateBuffer(
            { static_cast<uint64>(CompactedTriCapacity) * 3ull * sizeof(uint32), sizeof(uint32),
              EBufferUsageFlags::StorageBuffer,
              "GPUDriven_CompactedIndices" });
        CompactedMetaBuffer = RHI.CreateBuffer(
            { static_cast<uint64>(CompactedTriCapacity) * sizeof(FCompactedTriMetaGPU), sizeof(FCompactedTriMetaGPU),
              EBufferUsageFlags::StorageBuffer,
              "GPUDriven_CompactedTriMeta" });
    }

    const uint32 QueueCap = std::max(4096u, NewCap * 2u);
    HierarchyQueueCapacity = QueueCap;

    OccludedListBuffer = RHI.CreateBuffer(
        { static_cast<uint64>(QueueCap) * sizeof(FGPUMeshletInstance), sizeof(FGPUMeshletInstance),
          EBufferUsageFlags::StorageBuffer,
          "GPUDriven_OccludedList" });

    OccludedCountBuffer = RHI.CreateBuffer(
        { 16, 4,
          EBufferUsageFlags::StorageBuffer,
          "GPUDriven_OccludedCount" });
    OccludedInstanceListBuffer = RHI.CreateBuffer(
        { static_cast<uint64>(QueueCap) * sizeof(uint32), sizeof(uint32),
          EBufferUsageFlags::StorageBuffer,
          "GPUDriven_OccludedInstances" });
    OccludedInstanceCountBuffer = RHI.CreateBuffer(
        { 16, 4,
          EBufferUsageFlags::StorageBuffer,
          "GPUDriven_OccludedInstanceCount" });

    for (uint32 i = 0; i < 2; ++i)
    {
        CandidateNodeQueueBuffers[i] = RHI.CreateBuffer(
            { static_cast<uint64>(QueueCap) * sizeof(FGPUCandidateNode), sizeof(FGPUCandidateNode),
              EBufferUsageFlags::StorageBuffer | EBufferUsageFlags::TransferDst,
              FString("GPUDriven_CandidateNodeQueue_") + std::to_string(i) });
        CandidateNodeCountBuffers[i] = RHI.CreateBuffer(
            { 16, 4,
              EBufferUsageFlags::StorageBuffer,
              FString("GPUDriven_CandidateNodeCount_") + std::to_string(i) });
    }

    CandidateClusterBuffer = RHI.CreateBuffer(
        { static_cast<uint64>(QueueCap) * sizeof(FGPUMeshletInstance), sizeof(FGPUMeshletInstance),
          EBufferUsageFlags::StorageBuffer,
          "GPUDriven_CandidateClusters" });

    CandidateClusterCountBuffer = RHI.CreateBuffer(
        { 16, 4,
          EBufferUsageFlags::StorageBuffer,
          "GPUDriven_CandidateClusterCount" });

    VSMShadowClusterBuffer = RHI.CreateBuffer(
        { static_cast<uint64>(QueueCap) * sizeof(FGPUMeshletInstance), sizeof(FGPUMeshletInstance),
          EBufferUsageFlags::StorageBuffer,
          "GPUDriven_VSMDirtyShadowClusters" });
    VSMShadowClusterCountBuffer = RHI.CreateBuffer(
        { 16, 4,
          EBufferUsageFlags::StorageBuffer | EBufferUsageFlags::TransferSrc,
          "GPUDriven_VSMDirtyShadowClusterCount" });

    if (!PersistentQueueStateBuffer)
    {
        PersistentQueueStateBuffer = RHI.CreateBuffer(
            { sizeof(FPersistentHierarchyQueueStateGPU), sizeof(FPersistentHierarchyQueueStateGPU),
              EBufferUsageFlags::StorageBuffer,
              "GPUDriven_PersistentQueueState" });
    }
    if (!IndirectDispatchArgsBuffer)
    {
        IndirectDispatchArgsBuffer = RHI.CreateBuffer(
            { sizeof(FGPUDrawMeshTasksIndirectCommand), sizeof(FGPUDrawMeshTasksIndirectCommand),
              EBufferUsageFlags::StorageBuffer | EBufferUsageFlags::IndirectBuffer,
              "GPUDriven_IndirectDispatchArgs" });
    }

    VisibleClustersBuffer = RHI.CreateBuffer(
        { static_cast<uint64>(QueueCap) * sizeof(FGPUMeshletInstance), sizeof(FGPUMeshletInstance),
          EBufferUsageFlags::StorageBuffer,
          "Nanite_VisibleClusters" });
    VisibleClusterCountBuffer = RHI.CreateBuffer(
        { 16, 4,
          EBufferUsageFlags::StorageBuffer | EBufferUsageFlags::TransferSrc,
          "Nanite_VisibleClusterCount" });
    SWClusterListBuffer = RHI.CreateBuffer(
        { static_cast<uint64>(QueueCap) * sizeof(uint32), sizeof(uint32),
          EBufferUsageFlags::StorageBuffer,
          "Nanite_SWClusterList" });
    SWClusterCountBuffer = RHI.CreateBuffer(
        { 16, 4,
          EBufferUsageFlags::StorageBuffer | EBufferUsageFlags::TransferSrc,
          "Nanite_SWClusterCount" });
    if (!SWDispatchArgsBuffer)
    {
        SWDispatchArgsBuffer = RHI.CreateBuffer(
            { sizeof(FGPUDrawMeshTasksIndirectCommand), sizeof(FGPUDrawMeshTasksIndirectCommand),
              EBufferUsageFlags::StorageBuffer | EBufferUsageFlags::IndirectBuffer,
              "Nanite_SWDispatchArgs" });
    }

    BufferInstanceCapacity = NewCap;
}

FGBufferTargets FGPUDrivenVisibilityPass::AddToRDG(
    FRDGBuilder& Builder,
    FGPUScene& GPUScene,
    const FSceneView& View,
    FRDGTextureHandle* OutHiZHandle,
    uint64 FrameIndex,
    const FScene* SceneForSync,
    FVirtualShadowMapPass* AsyncEarlyVSMPass,
    FVisibilityDebugOutputs* OutDebugOutputs)
{
    const uint32 W = static_cast<uint32>(std::max(1, View.ViewportSize.X));
    const uint32 H = static_cast<uint32>(std::max(1, View.ViewportSize.Y));
    const ETextureUsageFlags RTFlags = ETextureUsageFlags::RenderTarget | ETextureUsageFlags::Sampled;

    FGBufferTargets Out;
    Out.GBufferA     = Builder.CreateTexture("GBuffer_AlbedoMetallic",  { W, H, 1, 1, EPixelFormat::R8G8B8A8_UNORM,     RTFlags | ETextureUsageFlags::Storage });
    Out.GBufferB     = Builder.CreateTexture("GBuffer_NormalRoughness", { W, H, 1, 1, EPixelFormat::R16G16B16A16_UNORM, RTFlags | ETextureUsageFlags::Storage });
    Out.GBufferC     = Builder.CreateTexture("GBuffer_EmissiveAO",      { W, H, 1, 1, EPixelFormat::R16G16B16A16_SFLOAT, RTFlags | ETextureUsageFlags::Storage });
    Out.MotionVector = Builder.CreateTexture("MotionVector", { W, H, 1, 1, EPixelFormat::R16G16_SFLOAT,      RTFlags | ETextureUsageFlags::Storage });
    Out.SceneDepth   = Builder.CreateTexture("SceneDepth",   { W, H, 1, 1, EPixelFormat::D32_SFLOAT,         ETextureUsageFlags::DepthStencil | ETextureUsageFlags::Sampled });

    if (!GDynamicRHI || !GPUScene.IsValid() || !InstanceCullPSO || !GPUScene.HasClusterDAG())
    {
        return Out;
    }

    EnsureHiZResources(*GDynamicRHI, W, H);
    const uint32 ClusterInstCount = GPUScene.GetTotalMeshletInstances();
    EnsureCullBuffers(*GDynamicRHI, ClusterInstCount);

    const bool bSWEnabled = bUseNaniteSWRaster && NaniteSWRasterPSO &&
                            GPUScene.MeshletUniqueVerticesBuffer && GPUScene.MeshletLocalTrianglesBuffer;
    const bool bNeedVis64 = bUnifiedVisBuffer64 || bSWEnabled;
    if (bNeedVis64 && (!VisBuffer64 || VisBuffer64Width != W || VisBuffer64Height != H))
    {
        VisBuffer64Width = W;
        VisBuffer64Height = H;
        VisBuffer64 = GDynamicRHI->CreateBuffer(
            { static_cast<uint64>(W) * static_cast<uint64>(H) * sizeof(uint64), sizeof(uint64),
              EBufferUsageFlags::StorageBuffer | EBufferUsageFlags::TransferDst,
              "Nanite_VisBuffer64" });
    }

    // Lock camera matrix SSBO slot to FrameSyncs[FrameIndex % GMaxFramesInFlight]
    const uint32 CamSlot = static_cast<uint32>(FrameIndex % GMaxFramesInFlight);
    CameraSlotIndex = CamSlot;
    FRHIBufferRef ActiveCamBuf = CameraMatrixBuffers[CamSlot];
    FCameraMatricesGPU CamData{};
    std::memcpy(CamData.ViewProj, View.ViewProjMatrix.Data(), sizeof(CamData.ViewProj));
    std::memcpy(CamData.PrevViewProj, View.PrevViewProjMatrix.Data(), sizeof(CamData.PrevViewProj));
    CamData.CameraPos[0] = View.CameraPosition.X;
    CamData.CameraPos[1] = View.CameraPosition.Y;
    CamData.CameraPos[2] = View.CameraPosition.Z;
    std::memcpy(CamData.ViewProjUnjittered, View.ViewProjMatrixUnjittered.Data(), sizeof(CamData.ViewProjUnjittered));
    std::memcpy(CamData.PrevViewProjUnjittered, View.PrevViewProjMatrixUnjittered.Data(), sizeof(CamData.PrevViewProjUnjittered));
    std::memcpy(CamData.InvViewProjUnjittered, View.InvViewProjMatrixUnjittered.Data(), sizeof(CamData.InvViewProjUnjittered));
    const float CurrP00 = View.ProjMatrix.M[0][0];
    const float CurrP11 = View.ProjMatrix.M[1][1];
    const float CurrNearZ = View.NearZ;
    if (!bHasPrevViewParams || View.bResetTemporalHistory)
    {
        PrevViewMatrix = View.ViewMatrix;
        PrevProjP00 = CurrP00;
        PrevProjP11 = CurrP11;
        PrevNearZ = CurrNearZ;
        bHasPrevViewParams = true;
    }
    std::memcpy(CamData.CurrView, View.ViewMatrix.Data(), sizeof(CamData.CurrView));
    std::memcpy(CamData.PrevView, PrevViewMatrix.Data(), sizeof(CamData.PrevView));
    CamData.CurrProjP00 = CurrP00;
    CamData.CurrProjP11 = CurrP11;
    CamData.CurrNearZ   = CurrNearZ;
    CamData.PrevProjP00 = PrevProjP00;
    CamData.PrevProjP11 = PrevProjP11;
    CamData.PrevNearZ   = PrevNearZ;
    PrevViewMatrix = View.ViewMatrix;
    PrevProjP00 = CurrP00;
    PrevProjP11 = CurrP11;
    PrevNearZ = CurrNearZ;

    FRDGTextureHandle VisBuffer;
    if (!bUnifiedVisBuffer64)
    {
        VisBuffer = Builder.CreateTexture("VisibilityBuffer",
            { W, H, 1, 1, EPixelFormat::R32_UINT, ETextureUsageFlags::RenderTarget | ETextureUsageFlags::Sampled });
    }

    const uint32 WriteIdx = bHasPrevHiZ ? (1u - HiZReadIdx) : 0u;
    const uint32 ReadIdx  = HiZReadIdx;
    const bool bUsePrevHiZ = bHasPrevHiZ;

    FRHITextureRef PrevHiZTex = HiZTextures[ReadIdx];
    FRHITextureRef CurrHiZTex = HiZTextures[WriteIdx];

    FRDGTextureHandle CurrHiZHandle = Builder.RegisterExternalTexture(
        "HiZPyramid_Curr", CurrHiZTex, bHiZInitialized[WriteIdx] ? ERHIAccess::SRVCompute : ERHIAccess::Unknown);
    bHiZInitialized[WriteIdx] = true;
    // Keep HiZ left in SRVCompute for downstream SSGI and next frame's Phase 1 culling
    Builder.QueueTextureExtraction(CurrHiZHandle, ERHIAccess::SRVCompute);
    if (OutHiZHandle)
    {
        *OutHiZHandle = CurrHiZHandle;
    }

    const uint32 InstCount = ClusterInstCount;
    const uint32 DispatchGroups = (InstCount + 255u) / 256u;
    const uint32 HiZW = HiZWidth;
    const uint32 HiZH = HiZHeight;
    const uint32 MipCount = HiZMipCount;

    // Helper lambda to record Hi-Z mip chain build (uses single-dispatch HiZSpdTailCS for all mips <= 64x64)
    const uint32 ActiveVis64Idx = (bNeedVis64 && VisBuffer64) ? VisBuffer64->GetBindlessIndex() : 0xFFFFFFFFu;
    auto RecordHiZBuild = [this, HiZW, HiZH, MipCount, W, H, ActiveVis64Idx](FRHICommandList& Cmd, const FRHITextureRef& DepthTex, const FRHITextureRef& HiZTex)
    {
        // Mip 0: read unified VisBuffer64 directly when DepthTex is null (zero SceneDepth transition),
        // otherwise combine full-res SceneDepth + optional VisBuffer64 SW depth.
        Cmd.SetComputePipeline(HiZMip0PSO);
        FHiZPushConstants PC0{ DepthTex ? DepthTex->GetBindlessIndex() : 0xFFFFFFFFu, HiZTex->GetMipBindlessUAVIndex(0), W, H, HiZW, HiZH, ActiveVis64Idx, 0u };
        Cmd.SetPushConstants(&PC0, sizeof(PC0));
        Cmd.Dispatch((HiZW + 7u) / 8u, (HiZH + 7u) / 8u, 1u);

        if (MipCount > 1)
        {
            uint32 PrevW = HiZW;
            uint32 PrevH = HiZH;
            uint32 Mip = 1u;
            while (Mip < MipCount)
            {
                Cmd.RHIMemoryBarrier(ERHIAccess::UAVCompute, ERHIAccess::UAVCompute);
                if (HiZSpdTailPSO && PrevW <= 64u && PrevH <= 64u)
                {
                    const uint32 NumBatch = std::min(4u, MipCount - Mip);
                    const uint32 U0 = HiZTex->GetMipBindlessUAVIndex(Mip);
                    const uint32 U1 = (NumBatch > 1u) ? HiZTex->GetMipBindlessUAVIndex(Mip + 1u) : U0;
                    const uint32 U2 = (NumBatch > 2u) ? HiZTex->GetMipBindlessUAVIndex(Mip + 2u) : U0;
                    const uint32 U3 = (NumBatch > 3u) ? HiZTex->GetMipBindlessUAVIndex(Mip + 3u) : U0;
                    FHiZPushConstants PCT{
                        HiZTex->GetMipBindlessUAVIndex(Mip - 1u),
                        (U0 & 0xFFFFu) | ((U1 & 0xFFFFu) << 16u),
                        PrevW,
                        PrevH,
                        (U2 & 0xFFFFu) | ((U3 & 0xFFFFu) << 16u),
                        NumBatch,
                        0xFFFFFFFFu,
                        0u
                    };
                    Cmd.SetComputePipeline(HiZSpdTailPSO);
                    Cmd.SetPushConstants(&PCT, sizeof(PCT));
                    Cmd.Dispatch(1u, 1u, 1u);
                    for (uint32 k = 0u; k < NumBatch; ++k)
                    {
                        PrevW = std::max(1u, PrevW / 2u);
                        PrevH = std::max(1u, PrevH / 2u);
                    }
                    Mip += NumBatch;
                }
                else
                {
                    const uint32 DstW = std::max(1u, PrevW / 2u);
                    const uint32 DstH = std::max(1u, PrevH / 2u);
                    FHiZPushConstants PCM{ HiZTex->GetMipBindlessUAVIndex(Mip - 1u), HiZTex->GetMipBindlessUAVIndex(Mip), PrevW, PrevH, DstW, DstH, 0xFFFFFFFFu, 0u };
                    Cmd.SetComputePipeline(HiZDownsamplePSO);
                    Cmd.SetPushConstants(&PCM, sizeof(PCM));
                    Cmd.Dispatch((DstW + 7u) / 8u, (DstH + 7u) / 8u, 1u);
                    PrevW = DstW;
                    PrevH = DstH;
                    ++Mip;
                }
            }
        }
    };

    // ------------------------------------------------------------------------
    // M36-1 (RDG-01): Register all GPU-Driven buffers into RDG for automatic
    // RAW/WAR/WAW barrier tracking (including SRVTaskMesh stage masks).
    // ------------------------------------------------------------------------
    const uint32 ReadbackSlot = static_cast<uint32>(FrameIndex % GMaxFramesInFlight);
    FRHIBufferRef ActiveReadbackBuf = CullReadbackBuffers[ReadbackSlot];

    const bool bMeshNow = bUseMeshShaderPath && VisMeshOpaquePSO && VisMeshPSO && BuildMeshTaskArgsPSO &&
                          GPUScene.MeshletUniqueVerticesBuffer && GPUScene.MeshletLocalTrianglesBuffer;

    FRDGBufferHandle DrawArgsH      = Builder.RegisterExternalBuffer("GPUDriven_DrawArgs", DrawArgsBuffer, ERHIAccess::IndirectArgs);
    FRDGBufferHandle DrawCountH     = Builder.RegisterExternalBuffer("GPUDriven_DrawCount", DrawCountBuffer, ERHIAccess::IndirectArgs);
    FRDGBufferHandle NodeQueue0H    = Builder.RegisterExternalBuffer("GPUDriven_CandidateNodeQueue_0", CandidateNodeQueueBuffers[0], ERHIAccess::UAVCompute);
    FRDGBufferHandle NodeQueue1H    = Builder.RegisterExternalBuffer("GPUDriven_CandidateNodeQueue_1", CandidateNodeQueueBuffers[1], ERHIAccess::UAVCompute);
    FRDGBufferHandle NodeCount0H    = Builder.RegisterExternalBuffer("GPUDriven_CandidateNodeCount_0", CandidateNodeCountBuffers[0], ERHIAccess::UAVCompute);
    FRDGBufferHandle NodeCount1H    = Builder.RegisterExternalBuffer("GPUDriven_CandidateNodeCount_1", CandidateNodeCountBuffers[1], ERHIAccess::UAVCompute);
    FRDGBufferHandle CandClusterH   = Builder.RegisterExternalBuffer("GPUDriven_CandidateClusters", CandidateClusterBuffer, ERHIAccess::UAVCompute);
    FRDGBufferHandle CandClusterCntH= Builder.RegisterExternalBuffer("GPUDriven_CandidateClusterCount", CandidateClusterCountBuffer, ERHIAccess::UAVCompute);
    FRDGBufferHandle DispatchArgsH  = Builder.RegisterExternalBuffer("GPUDriven_IndirectDispatchArgs", IndirectDispatchArgsBuffer, ERHIAccess::UAVCompute);
    FRDGBufferHandle OccListH       = Builder.RegisterExternalBuffer("GPUDriven_OccludedList", OccludedListBuffer, ERHIAccess::UAVCompute);
    FRDGBufferHandle OccCntH        = Builder.RegisterExternalBuffer("GPUDriven_OccludedCount", OccludedCountBuffer, ERHIAccess::UAVCompute);
    FRDGBufferHandle OccInstListH   = Builder.RegisterExternalBuffer("GPUDriven_OccludedInstances", OccludedInstanceListBuffer, ERHIAccess::UAVCompute);
    FRDGBufferHandle OccInstCntH    = Builder.RegisterExternalBuffer("GPUDriven_OccludedInstanceCount", OccludedInstanceCountBuffer, ERHIAccess::UAVCompute);
    Builder.QueueBufferExtraction(OccInstListH, ERHIAccess::UAVCompute);
    Builder.QueueBufferExtraction(OccInstCntH, ERHIAccess::UAVCompute);
    FRDGBufferHandle VisClustersH   = Builder.RegisterExternalBuffer("Nanite_VisibleClusters", VisibleClustersBuffer, ERHIAccess::UAVCompute);
    FRDGBufferHandle VisClusterCntH = Builder.RegisterExternalBuffer("Nanite_VisibleClusterCount", VisibleClusterCountBuffer, ERHIAccess::UAVCompute);
    FRDGBufferHandle SWListH        = Builder.RegisterExternalBuffer("Nanite_SWClusterList", SWClusterListBuffer, ERHIAccess::UAVCompute);
    FRDGBufferHandle SWCntH         = Builder.RegisterExternalBuffer("Nanite_SWClusterCount", SWClusterCountBuffer, ERHIAccess::UAVCompute);
    FRDGBufferHandle SWDispatchArgsH= Builder.RegisterExternalBuffer("Nanite_SWDispatchArgs", SWDispatchArgsBuffer, ERHIAccess::UAVCompute);
    FRDGBufferHandle VisBuffer64H;
    if (bNeedVis64 && VisBuffer64)
    {
        VisBuffer64H = Builder.RegisterExternalBuffer("Nanite_VisBuffer64", VisBuffer64, ERHIAccess::UAVCompute);
        Builder.QueueBufferExtraction(VisBuffer64H, ERHIAccess::UAVCompute);
    }
    Builder.QueueBufferExtraction(DrawArgsH, ERHIAccess::IndirectArgs);
    Builder.QueueBufferExtraction(DrawCountH, ERHIAccess::IndirectArgs);
    Builder.QueueBufferExtraction(NodeQueue0H, ERHIAccess::UAVCompute);
    Builder.QueueBufferExtraction(NodeQueue1H, ERHIAccess::UAVCompute);
    Builder.QueueBufferExtraction(NodeCount0H, ERHIAccess::UAVCompute);
    Builder.QueueBufferExtraction(NodeCount1H, ERHIAccess::UAVCompute);
    Builder.QueueBufferExtraction(CandClusterH, ERHIAccess::UAVCompute);
    Builder.QueueBufferExtraction(CandClusterCntH, ERHIAccess::UAVCompute);
    Builder.QueueBufferExtraction(DispatchArgsH, ERHIAccess::UAVCompute);
    Builder.QueueBufferExtraction(OccListH, ERHIAccess::UAVCompute);
    Builder.QueueBufferExtraction(OccCntH, ERHIAccess::UAVCompute);
    Builder.QueueBufferExtraction(VisClustersH, ERHIAccess::UAVCompute);
    Builder.QueueBufferExtraction(VisClusterCntH, ERHIAccess::UAVCompute);
    Builder.QueueBufferExtraction(SWListH, ERHIAccess::UAVCompute);
    Builder.QueueBufferExtraction(SWCntH, ERHIAccess::UAVCompute);
    Builder.QueueBufferExtraction(SWDispatchArgsH, ERHIAccess::UAVCompute);

    FRDGBufferHandle MeshTaskArgsH;
    FRDGBufferHandle CompactDispatchArgsH;
    FRDGBufferHandle CompactIdxH;
    FRDGBufferHandle CompactMetaH;
    FRDGBufferHandle CompactArgsH;
    if (bMeshNow)
    {
        MeshTaskArgsH = Builder.RegisterExternalBuffer("GPUDriven_MeshTaskArgs", MeshTaskArgsBuffer, ERHIAccess::IndirectArgs);
        Builder.QueueBufferExtraction(MeshTaskArgsH, ERHIAccess::IndirectArgs);
    }
    else
    {
        CompactDispatchArgsH = Builder.RegisterExternalBuffer("GPUDriven_CompactDispatchArgs", CompactDispatchArgsBuffer, ERHIAccess::IndirectArgs);
        CompactIdxH  = Builder.RegisterExternalBuffer("GPUDriven_CompactedIndices", CompactedIndexBuffer, ERHIAccess::SRVGraphics);
        CompactMetaH = Builder.RegisterExternalBuffer("GPUDriven_CompactedTriMeta", CompactedMetaBuffer, ERHIAccess::SRVGraphics);
        CompactArgsH = Builder.RegisterExternalBuffer("GPUDriven_CompactedDrawArgs", CompactedDrawArgsBuffer, ERHIAccess::IndirectArgs);
        Builder.QueueBufferExtraction(CompactDispatchArgsH, ERHIAccess::IndirectArgs);
        Builder.QueueBufferExtraction(CompactIdxH, ERHIAccess::SRVGraphics);
        Builder.QueueBufferExtraction(CompactMetaH, ERHIAccess::SRVGraphics);
        Builder.QueueBufferExtraction(CompactArgsH, ERHIAccess::IndirectArgs);
    }

    TArray<FRDGBufferUsage> CullBufReads;
    if (GPUScene.GetInstanceBufferRDG().IsValid())
    {
        CullBufReads.push_back({ GPUScene.GetInstanceBufferRDG(), ERHIAccess::SRVCompute });
    }
    TArray<FRDGBufferUsage> RasterBufReads;
    if (GPUScene.GetInstanceBufferRDG().IsValid())
    {
        RasterBufReads.push_back({ GPUScene.GetInstanceBufferRDG(), bMeshNow ? ERHIAccess::SRVTaskMesh : ERHIAccess::SRVGraphics });
    }
    if (GPUScene.GetInstanceOverrideBufferRDG().IsValid())
    {
        RasterBufReads.push_back({ GPUScene.GetInstanceOverrideBufferRDG(), bMeshNow ? ERHIAccess::SRVTaskMesh : ERHIAccess::SRVGraphics });
    }

    // ------------------------------------------------------------------------
    // Stage 1: Instance Culling -> Emit candidate BVH root nodes (Main View + VSM Dirty Shadow ViewMask)
    // ------------------------------------------------------------------------
    const uint32 SceneInstCount = GPUScene.GetInstanceCount();
    const uint32 BVHDepth = std::clamp(GPUScene.GetMaxBVHDepth(), 1u, 12u);
    const float ProjScaleY = std::abs(View.ProjMatrix.M[1][1]) * static_cast<float>(H) * 0.5f;

    const bool bEnableMultiViewVSM = (AsyncEarlyVSMPass != nullptr) &&
                                     (AsyncEarlyVSMPass->GetVirtualPageTableBuffer() != nullptr) &&
                                     (VSMShadowClusterBuffer != nullptr) &&
                                     (VSMShadowClusterCountBuffer != nullptr) &&
                                     (MultiViewShadowUniformBuffers[CamSlot] != nullptr);
    FRHIBufferRef ActiveMVShadowUBuf = bEnableMultiViewVSM ? MultiViewShadowUniformBuffers[CamSlot] : nullptr;
    FMultiViewShadowCullUniformGPU MVShadowU{};
    FRDGBufferHandle VSMPageTableForCullH;
    FrameVSMShadowClusterHandle = {};
    FrameVSMShadowClusterCountHandle = {};
    FRDGBufferHandle VSMShadowClusterH;
    FRDGBufferHandle VSMShadowClusterCntH;
    TArray<FRDGBufferUsage> MultiViewCullBufReads = CullBufReads;
    if (bEnableMultiViewVSM)
    {
        VSMPageTableForCullH = AsyncEarlyVSMPass->EnsureFramePageTableRDG(Builder, FrameIndex);
        if (VSMPageTableForCullH.IsValid())
        {
            MultiViewCullBufReads.push_back({ VSMPageTableForCullH, ERHIAccess::SRVCompute });
        }
        VSMShadowClusterH    = Builder.RegisterExternalBuffer("GPUDriven_VSMDirtyShadowClusters", VSMShadowClusterBuffer, ERHIAccess::UAVCompute);
        VSMShadowClusterCntH = Builder.RegisterExternalBuffer("GPUDriven_VSMDirtyShadowClusterCount", VSMShadowClusterCountBuffer, ERHIAccess::UAVCompute);
        Builder.QueueBufferExtraction(VSMShadowClusterH, ERHIAccess::SRVCompute);
        Builder.QueueBufferExtraction(VSMShadowClusterCntH, ERHIAccess::SRVCompute);
        FrameVSMShadowClusterHandle      = VSMShadowClusterH;
        FrameVSMShadowClusterCountHandle = VSMShadowClusterCntH;

        MVShadowU.LightViewProj0.StoreFrom(View.ViewProjMatrixUnjittered);
        MVShadowU.VSMPageTableBufIdx       = AsyncEarlyVSMPass->GetVirtualPageTableBuffer()->GetBindlessIndex();
        MVShadowU.ShadowClusterOutBufIdx   = VSMShadowClusterBuffer->GetBindlessIndex();
        MVShadowU.ShadowClusterCountBufIdx = VSMShadowClusterCountBuffer->GetBindlessIndex();
        MVShadowU.VirtualPageDim           = FVirtualShadowMapPass::VirtualPageDim;
        MVShadowU.ShadowErrorScalePx       = static_cast<float>(FVirtualShadowMapPass::VirtualPageDim * 64u);
        MVShadowU.ShadowMaxPixelError      = 2.0f;
        MVShadowU.MaxShadowClusters        = HierarchyQueueCapacity;
        MVShadowU.bHasActiveVSMView        = 1u;
    }

    TArray<FRDGTextureUsage> InstCullTexReads;
    FRDGTextureHandle SharedPrevHiZH;
    if (bUsePrevHiZ && PrevHiZTex)
    {
        SharedPrevHiZH = Builder.RegisterExternalTexture("HiZPyramid_Prev", PrevHiZTex, ERHIAccess::SRVCompute);
        InstCullTexReads.push_back({ SharedPrevHiZH, ERHIAccess::SRVCompute });
    }
    TArray<FRDGBufferUsage> InstCullWrites = {
        { NodeQueue0H,     ERHIAccess::UAVCompute },
        { NodeCount0H,     ERHIAccess::UAVCompute },
        { CandClusterCntH, ERHIAccess::UAVCompute },
        { DrawCountH,      ERHIAccess::UAVCompute },
        { OccCntH,         ERHIAccess::UAVCompute },
        { OccInstListH,    ERHIAccess::UAVCompute },
        { OccInstCntH,     ERHIAccess::UAVCompute },
        { VisClusterCntH,  ERHIAccess::UAVCompute },
        { SWCntH,          ERHIAccess::UAVCompute }
    };
    if (VSMShadowClusterCntH.IsValid())
    {
        InstCullWrites.push_back({ VSMShadowClusterCntH, ERHIAccess::UAVCompute });
    }
    Builder.AddPass("GPUDriven_InstanceCull", InstCullTexReads, {},
        MultiViewCullBufReads,
        InstCullWrites,
        [this, &GPUScene, ActiveCamBuf, ActiveMVShadowUBuf, MVShadowU, bEnableMultiViewVSM, ActiveReadbackBuf, ReadbackSlot, CamData, InstCount, SceneInstCount, PrevHiZTex, bUsePrevHiZ, HiZW, HiZH, MipCount](FRDGPassExecuteContext& Ctx)
    {
        auto& Cmd = Ctx.RHICmdList;

        if (ActiveReadbackBuf)
        {
            Cmd.ExecuteCustomNative([this, ReadbackSlot, ActiveReadbackBuf, InstCount](void*)
            {
                if (bReadbackSlotReady[ReadbackSlot] && ActiveReadbackBuf->GetMappedData())
                {
                    const uint32* Data = static_cast<const uint32*>(ActiveReadbackBuf->GetMappedData());
                    LastPhase1Visible.store(Data[0], std::memory_order_relaxed);
                    LastPhase2Visible.store(Data[1], std::memory_order_relaxed);
                    LastTotalClusters.store(ReadbackSlotTotal[ReadbackSlot], std::memory_order_relaxed);
                    bHasCullStats.store(true, std::memory_order_release);
                }
                ReadbackSlotTotal[ReadbackSlot] = InstCount;
                bReadbackSlotReady[ReadbackSlot] = true;
            });
        }

        Cmd.RHIMemoryBarrier(ERHIAccess::UAVCompute | ERHIAccess::CopySrc | ERHIAccess::CopyDst, ERHIAccess::CopyDst);
        Cmd.UpdateBuffer(ActiveCamBuf, &CamData, sizeof(CamData));
        if (bEnableMultiViewVSM && ActiveMVShadowUBuf)
        {
            Cmd.UpdateBuffer(ActiveMVShadowUBuf, &MVShadowU, sizeof(MVShadowU));
            Cmd.FillBuffer(VSMShadowClusterCountBuffer, 0, 4, 0);
        }
        Cmd.FillBuffer(CandidateNodeQueueBuffers[0], 0, static_cast<uint64>(HierarchyQueueCapacity) * sizeof(FGPUCandidateNode), 0xFFFFFFFFu);
        Cmd.FillBuffer(CandidateNodeCountBuffers[0], 0, 4, 0);
        Cmd.FillBuffer(CandidateClusterCountBuffer, 0, 4, 0);
        Cmd.FillBuffer(DrawCountBuffer, 0, 4, 0);
        Cmd.FillBuffer(OccludedCountBuffer, 0, 4, 0);
        Cmd.FillBuffer(OccludedInstanceCountBuffer, 0, 4, 0);
        if (GPUScene.HasVirtualClusterPages()) Cmd.FillBuffer(GPUScene.PageFaultCountBuffer, 0, 4, 0);
        Cmd.FillBuffer(VisibleClusterCountBuffer, 0, 4, 0);
        Cmd.FillBuffer(SWClusterCountBuffer, 0, 4, 0);
        Cmd.RHIMemoryBarrier(ERHIAccess::CopyDst, ERHIAccess::UAVCompute);

        FHierarchyCullPC PC{};
        PC.CameraBufferIdx    = ActiveCamBuf->GetBindlessIndex();
        PC.InstanceBufferIdx  = GPUScene.InstanceBuffer->GetBindlessIndex();
        PC.InstanceRootBufIdx = GPUScene.InstanceBVHRootBuffer->GetBindlessIndex();
        PC.CountInBufIdx      = (bEnableMultiViewVSM && ActiveMVShadowUBuf) ? ActiveMVShadowUBuf->GetBindlessIndex() : 0xFFFFFFFFu;
        PC.QueueOutBufIdx     = CandidateNodeQueueBuffers[0]->GetBindlessIndex();
        PC.CountOutBufIdx     = CandidateNodeCountBuffers[0]->GetBindlessIndex();
        PC.ItemCount          = SceneInstCount;
        PC.MaxQueueCapacity   = HierarchyQueueCapacity;
        PC.HiZTexIdx          = (bUsePrevHiZ && PrevHiZTex) ? PrevHiZTex->GetBindlessIndex() : 0u;
        PC.SamplerIdx         = NearestClampSampler->GetBindlessIndex();
        PC.HiZWidth           = HiZW;
        PC.HiZHeight          = HiZH;
        PC.HiZMipCount        = MipCount;
        PC.Flags              = ((bUsePrevHiZ && PrevHiZTex) ? 1u : 0u) | ((bEnableMultiViewVSM && ActiveMVShadowUBuf) ? 64u : 0u);
        PC.OccludedBufIdx     = OccludedInstanceListBuffer->GetBindlessIndex();
        PC.OccludedCountBufIdx= OccludedInstanceCountBuffer->GetBindlessIndex();

        Cmd.SetComputePipeline(InstanceCullPSO);
        Cmd.SetPushConstants(&PC, sizeof(PC));
        Cmd.Dispatch((SceneInstCount + 63u) / 64u, 1u, 1u);
    });

    // ------------------------------------------------------------------------
    // Stage 2: Single-Dispatch Persistent Threads MPMP BVH/DAG Work-Stealing Queue
    // (Eliminates 2*BVHDepth global UAV->IndirectArgs barriers!)
    // ------------------------------------------------------------------------
    FRDGBufferHandle PersQueueStateH;
    if (PersistentQueueStateBuffer)
    {
        PersQueueStateH = Builder.RegisterExternalBuffer("GPUDriven_PersistentQueueState", PersistentQueueStateBuffer, ERHIAccess::UAVCompute);
        Builder.QueueBufferExtraction(PersQueueStateH, ERHIAccess::UAVCompute);
    }
    TArray<FRDGBufferUsage> HierWrites = {
        { NodeQueue0H,     ERHIAccess::UAVCompute },
        { NodeQueue1H,     ERHIAccess::UAVCompute },
        { NodeCount0H,     ERHIAccess::UAVCompute },
        { NodeCount1H,     ERHIAccess::UAVCompute },
        { CandClusterH,    ERHIAccess::UAVCompute },
        { CandClusterCntH, ERHIAccess::UAVCompute },
        { DispatchArgsH,   ERHIAccess::UAVCompute }
    };
    if (PersQueueStateH.IsValid()) HierWrites.push_back({ PersQueueStateH, ERHIAccess::UAVCompute });
    if (VSMShadowClusterH.IsValid()) HierWrites.push_back({ VSMShadowClusterH, ERHIAccess::UAVCompute });
    if (VSMShadowClusterCntH.IsValid()) HierWrites.push_back({ VSMShadowClusterCntH, ERHIAccess::UAVCompute });

    Builder.AddPass("GPUDriven_HierarchyCull", {}, {},
        MultiViewCullBufReads,
        HierWrites,
        [this, &GPUScene, ActiveCamBuf, ActiveMVShadowUBuf, bEnableMultiViewVSM, BVHDepth, ProjScaleY, SceneInstCount](FRDGPassExecuteContext& Ctx)
    {
        auto& Cmd = Ctx.RHICmdList;
        if (InitPersistentQueuePSO && PersistentHierarchyCullPSO && PersistentQueueStateBuffer)
        {
            FHierarchyCullPC InitPC{};
            InitPC.CountInBufIdx    = CandidateNodeCountBuffers[0]->GetBindlessIndex();
            InitPC.CountOutBufIdx   = PersistentQueueStateBuffer->GetBindlessIndex();
            InitPC.MaxQueueCapacity = HierarchyQueueCapacity;
            Cmd.SetComputePipeline(InitPersistentQueuePSO);
            Cmd.SetPushConstants(&InitPC, sizeof(InitPC));
            Cmd.Dispatch(1u, 1u, 1u);

            Cmd.RHIMemoryBarrier(ERHIAccess::UAVCompute, ERHIAccess::UAVCompute);

            FHierarchyCullPC PersPC{};
            PersPC.CameraBufferIdx     = ActiveCamBuf->GetBindlessIndex();
            PersPC.InstanceBufferIdx   = GPUScene.InstanceBuffer->GetBindlessIndex();
            PersPC.BVHNodeBufferIdx    = GPUScene.BVHNodeBuffer->GetBindlessIndex();
            PersPC.QueueInBufIdx       = CandidateNodeQueueBuffers[0]->GetBindlessIndex();
            PersPC.CountInBufIdx       = (bEnableMultiViewVSM && ActiveMVShadowUBuf) ? ActiveMVShadowUBuf->GetBindlessIndex() : 0xFFFFFFFFu;
            PersPC.CountOutBufIdx      = PersistentQueueStateBuffer->GetBindlessIndex();
            PersPC.Flags               = (bEnableMultiViewVSM && ActiveMVShadowUBuf) ? 64u : 0u;
            PersPC.DrawArgsBufIdx      = CandidateClusterBuffer->GetBindlessIndex();
            PersPC.DrawCountBufIdx     = CandidateClusterCountBuffer->GetBindlessIndex();
            PersPC.MaxQueueCapacity    = HierarchyQueueCapacity;
            PersPC.PixelErrorThreshold    = 1.0f;
            PersPC.ProjScaleY             = ProjScaleY;
            PersPC.ClusterPageTableBufIdx = GPUScene.HasVirtualClusterPages() ? GPUScene.ClusterPageTableBuffer->GetBindlessIndex()   : 0xFFFFFFFFu;
            PersPC.MeshletPageMapBufIdx   = GPUScene.HasVirtualClusterPages() ? GPUScene.MeshletVirtualPageBuffer->GetBindlessIndex() : 0xFFFFFFFFu;
            PersPC.PageFaultQueueBufIdx   = GPUScene.HasVirtualClusterPages() ? GPUScene.PageFaultQueueBuffer->GetBindlessIndex()     : 0xFFFFFFFFu;
            PersPC.PageFaultCountBufIdx   = GPUScene.HasVirtualClusterPages() ? GPUScene.PageFaultCountBuffer->GetBindlessIndex()     : 0xFFFFFFFFu;
            Cmd.SetComputePipeline(PersistentHierarchyCullPSO);
            Cmd.SetPushConstants(&PersPC, sizeof(PersPC));
            const uint32 PersistentGroups = std::clamp((SceneInstCount + 15u) / 16u, 16u, 32u);
            Cmd.Dispatch(PersistentGroups, 1u, 1u);
            return;
        }
        for (uint32 Step = 0; Step < BVHDepth; ++Step)
        {
            const uint32 InSlot = Step & 1u;
            const uint32 OutSlot = 1u - InSlot;

            FHierarchyCullPC ArgsPC{};
            ArgsPC.CountInBufIdx    = CandidateNodeCountBuffers[InSlot]->GetBindlessIndex();
            ArgsPC.QueueOutBufIdx   = IndirectDispatchArgsBuffer->GetBindlessIndex();
            ArgsPC.CountOutBufIdx   = CandidateNodeCountBuffers[OutSlot]->GetBindlessIndex();
            ArgsPC.MaxQueueCapacity = HierarchyQueueCapacity;
            ArgsPC.Flags            = 4u; // Reset OutSlot counter
            Cmd.SetComputePipeline(BuildDispatchArgsPSO);
            Cmd.SetPushConstants(&ArgsPC, sizeof(ArgsPC));
            Cmd.Dispatch(1u, 1u, 1u);

            Cmd.TransitionBuffer(IndirectDispatchArgsBuffer, ERHIAccess::UAVCompute, ERHIAccess::IndirectArgs);
            Cmd.RHIMemoryBarrier(ERHIAccess::UAVCompute, ERHIAccess::UAVCompute);

            FHierarchyCullPC HierPC{};
            HierPC.CameraBufferIdx  = ActiveCamBuf->GetBindlessIndex();
            HierPC.InstanceBufferIdx= GPUScene.InstanceBuffer->GetBindlessIndex();
            HierPC.BVHNodeBufferIdx = GPUScene.BVHNodeBuffer->GetBindlessIndex();
            HierPC.QueueInBufIdx    = CandidateNodeQueueBuffers[InSlot]->GetBindlessIndex();
            HierPC.CountInBufIdx    = CandidateNodeCountBuffers[InSlot]->GetBindlessIndex();
            HierPC.QueueOutBufIdx   = CandidateNodeQueueBuffers[OutSlot]->GetBindlessIndex();
            HierPC.CountOutBufIdx   = CandidateNodeCountBuffers[OutSlot]->GetBindlessIndex();
            HierPC.DrawArgsBufIdx   = CandidateClusterBuffer->GetBindlessIndex();
            HierPC.DrawCountBufIdx  = CandidateClusterCountBuffer->GetBindlessIndex();
            HierPC.MaxQueueCapacity = HierarchyQueueCapacity;
            HierPC.PixelErrorThreshold = 1.0f;
            HierPC.ProjScaleY          = ProjScaleY;
            Cmd.SetComputePipeline(HierarchyCullPSO);
            Cmd.SetPushConstants(&HierPC, sizeof(HierPC));
            Cmd.DispatchIndirect(IndirectDispatchArgsBuffer, 0);

            Cmd.TransitionBuffer(IndirectDispatchArgsBuffer, ERHIAccess::IndirectArgs, ERHIAccess::UAVCompute);
            Cmd.RHIMemoryBarrier(ERHIAccess::UAVCompute, ERHIAccess::UAVCompute);
        }
    });

    // ------------------------------------------------------------------------
    // Stage 3a: Phase 1 Candidate Cluster LOD Cut + Frustum/Cone/PrevHiZ Cull
    // ------------------------------------------------------------------------
    TArray<FRDGTextureUsage> Phase1TexReads;
    if (SharedPrevHiZH.IsValid())
    {
        Phase1TexReads.push_back({ SharedPrevHiZH, ERHIAccess::SRVCompute });
    }
    Builder.AddPass("GPUDriven_Phase1_ClusterCull", Phase1TexReads, {},
        CullBufReads,
        {
            { CandClusterH,    ERHIAccess::SRVCompute },
            { CandClusterCntH, ERHIAccess::SRVCompute },
            { DispatchArgsH,   ERHIAccess::UAVCompute },
            { DrawArgsH,       ERHIAccess::UAVCompute },
            { DrawCountH,      ERHIAccess::UAVCompute },
            { OccListH,        ERHIAccess::UAVCompute },
            { OccCntH,         ERHIAccess::UAVCompute },
            { VisClustersH,    ERHIAccess::UAVCompute },
            { VisClusterCntH,  ERHIAccess::UAVCompute },
            { SWListH,         ERHIAccess::UAVCompute },
            { SWCntH,          ERHIAccess::UAVCompute }
        },
        [this, &GPUScene, ActiveCamBuf, PrevHiZTex, bUsePrevHiZ, bSWEnabled, HiZW, HiZH, MipCount, ProjScaleY](FRDGPassExecuteContext& Ctx)
    {
        auto& Cmd = Ctx.RHICmdList;

        FHierarchyCullPC ArgsPC{};
        ArgsPC.CountInBufIdx    = CandidateClusterCountBuffer->GetBindlessIndex();
        ArgsPC.QueueOutBufIdx   = IndirectDispatchArgsBuffer->GetBindlessIndex();
        ArgsPC.MaxQueueCapacity = HierarchyQueueCapacity;
        Cmd.SetComputePipeline(BuildDispatchArgsPSO);
        Cmd.SetPushConstants(&ArgsPC, sizeof(ArgsPC));
        Cmd.Dispatch(1u, 1u, 1u);

        Cmd.TransitionBuffer(IndirectDispatchArgsBuffer, ERHIAccess::UAVCompute, ERHIAccess::IndirectArgs);
        Cmd.RHIMemoryBarrier(ERHIAccess::UAVCompute, ERHIAccess::UAVCompute);

        const uint32 ActiveOverrideIdx = (GPUScene.HasActiveDitherOverrides() && GPUScene.GetActiveInstanceOverrideBuffer())
                                         ? GPUScene.GetActiveInstanceOverrideBuffer()->GetBindlessIndex()
                                         : 0xFFFFFFFFu;

        FHierarchyCullPC PC{};
        PC.CameraBufferIdx         = ActiveCamBuf->GetBindlessIndex();
        PC.InstanceBufferIdx       = GPUScene.InstanceBuffer->GetBindlessIndex();
        PC.MeshletBufferIdx        = GPUScene.MeshletBuffer->GetBindlessIndex();
        PC.ClusterLODInfoBufIdx    = GPUScene.ClusterLODInfoBuffer->GetBindlessIndex();
        PC.QueueInBufIdx           = CandidateClusterBuffer->GetBindlessIndex();
        PC.CountInBufIdx           = CandidateClusterCountBuffer->GetBindlessIndex();
        PC.QueueOutBufIdx          = SWClusterListBuffer->GetBindlessIndex();
        PC.CountOutBufIdx          = SWClusterCountBuffer->GetBindlessIndex();
        PC.DrawArgsBufIdx          = DrawArgsBuffer->GetBindlessIndex();
        PC.DrawCountBufIdx         = DrawCountBuffer->GetBindlessIndex();
        PC.OccludedBufIdx          = OccludedListBuffer->GetBindlessIndex();
        PC.OccludedCountBufIdx     = OccludedCountBuffer->GetBindlessIndex();
        PC.VisibleClustersBufIdx   = VisibleClustersBuffer->GetBindlessIndex();
        PC.VisibleClusterCountBufIdx = VisibleClusterCountBuffer->GetBindlessIndex();
        PC.SWPixelThreshold        = 32.0f;
        PC.OverrideBufferIdx       = ActiveOverrideIdx;
        PC.HiZTexIdx               = PrevHiZTex ? PrevHiZTex->GetBindlessIndex() : 0u;
        PC.SamplerIdx              = NearestClampSampler->GetBindlessIndex();
        PC.MaxQueueCapacity        = HierarchyQueueCapacity;
        PC.PixelErrorThreshold     = 1.0f;
        PC.ProjScaleY              = ProjScaleY;
        PC.HiZWidth                = HiZW;
        PC.HiZHeight               = HiZH;
        PC.HiZMipCount             = MipCount;
        PC.Flags                   = (bUsePrevHiZ ? 1u : 0u) | 8u | (bSWEnabled ? 16u : 0u);

        Cmd.SetComputePipeline(Phase1ClusterCullPSO);
        Cmd.SetPushConstants(&PC, sizeof(PC));
        Cmd.DispatchIndirect(IndirectDispatchArgsBuffer, 0);

        Cmd.TransitionBuffer(IndirectDispatchArgsBuffer, ERHIAccess::IndirectArgs, ERHIAccess::UAVCompute);
    });

    if (ActiveReadbackBuf)
    {
        Builder.AddPass("GPUDriven_Phase1_Readback", {}, {},
            { { DrawCountH, ERHIAccess::CopySrc } },
            {},
            [this, ActiveReadbackBuf](FRDGPassExecuteContext& Ctx)
        {
            Ctx.RHICmdList.CopyBuffer(DrawCountBuffer, 0, ActiveReadbackBuf, 0, 4);
        }, /*bNeverCull=*/true);
    }

    if (bMeshNow)
    {
        // Pass 1b: Build VkDrawMeshTasksIndirectCommandEXT
        Builder.AddPass("GPUDriven_Phase1_BuildMeshArgs", {}, {},
            { { DrawCountH, ERHIAccess::SRVCompute } },
            { { MeshTaskArgsH, ERHIAccess::UAVCompute } },
            [this](FRDGPassExecuteContext& Ctx)
        {
            auto& Cmd = Ctx.RHICmdList;
            FCompactPC CPC{};
            CPC.VisibleCountIdx = DrawCountBuffer->GetBindlessIndex();
            CPC.MeshTaskArgsOrVis64Idx = MeshTaskArgsBuffer->GetBindlessIndex();
            Cmd.SetComputePipeline(BuildMeshTaskArgsPSO);
            Cmd.SetPushConstants(&CPC, sizeof(CPC));
            Cmd.Dispatch(1u, 1u, 1u);
        });

        // Pass 1c: Phase 1 Task+Mesh VisBuffer Raster (unified 64-bit atomicMax VisBuffer64 or legacy R32_UINT RT)
        TArray<FRDGBufferUsage> MeshReads = RasterBufReads;
        MeshReads.push_back({ DrawArgsH, ERHIAccess::SRVTaskMesh });
        MeshReads.push_back({ DrawCountH, ERHIAccess::SRVTaskMesh });
        MeshReads.push_back({ MeshTaskArgsH, ERHIAccess::IndirectArgs });

        TArray<FRDGTextureUsage> P1TexWrites = { { Out.SceneDepth, ERHIAccess::DSVWrite } };
        TArray<FRDGBufferUsage> P1BufWrites;
        if (bUnifiedVisBuffer64 && VisBuffer64H.IsValid())
        {
            P1BufWrites.push_back({ VisBuffer64H, ERHIAccess::UAVGraphics });
        }
        else
        {
            P1TexWrites.push_back({ VisBuffer, ERHIAccess::RTV });
        }

        Builder.AddPass("GPUDriven_Phase1_Raster", {},
            P1TexWrites,
            MeshReads,
            P1BufWrites,
            [this, VisBuffer, Out, &GPUScene, View, W, H, ActiveVis64Idx](FRDGPassExecuteContext& Ctx)
        {
            auto& Cmd = Ctx.RHICmdList;
            if (bUnifiedVisBuffer64 && VisBuffer64)
            {
                Cmd.RHIMemoryBarrier(ERHIAccess::UAVGraphics, ERHIAccess::CopyDst);
                Cmd.FillBuffer(VisBuffer64, 0, static_cast<uint64>(W) * static_cast<uint64>(H) * sizeof(uint64), 0u);
                Cmd.RHIMemoryBarrier(ERHIAccess::CopyDst, ERHIAccess::UAVGraphics);
            }

            FRHIRenderingInfo Info;
            Info.RenderArea = View.ViewportSize;
            if (!bUnifiedVisBuffer64)
            {
                Info.ColorAttachments = {
                    { Ctx.GetTexture(VisBuffer), ELoadOp::Clear, EStoreOp::Store, FLinearColor(0, 0, 0, 0) }
                };
            }
            Info.DepthAttachment = { Ctx.GetTexture(Out.SceneDepth), ELoadOp::Clear, EStoreOp::Store, 0.0f };

            const bool bHasMaskedOrDither = GPUScene.HasMaskedOrDitheredVisibility();
            const uint32 ActiveOverrideIdx = (GPUScene.HasActiveDitherOverrides() && GPUScene.GetActiveInstanceOverrideBuffer())
                                             ? GPUScene.GetActiveInstanceOverrideBuffer()->GetBindlessIndex()
                                             : 0xFFFFFFFFu;

            Cmd.BeginRendering(Info);
            Cmd.SetViewport(0, 0, static_cast<float>(View.ViewportSize.X), static_cast<float>(View.ViewportSize.Y));
            Cmd.SetScissor(0, 0, static_cast<uint32>(View.ViewportSize.X), static_cast<uint32>(View.ViewportSize.Y));

            FMeshVisPC MPC{};
            std::memcpy(MPC.ViewProj, View.ViewProjMatrix.Data(), sizeof(MPC.ViewProj));
            MPC.InstanceBufferIdx        = GPUScene.InstanceBuffer->GetBindlessIndex();
            MPC.MeshletBufferIdx         = GPUScene.MeshletBuffer->GetBindlessIndex();
            MPC.MeshletInstanceBufferIdx = VisibleClustersBuffer->GetBindlessIndex();
            MPC.MaterialBufferIdx        = GPUScene.MaterialBuffer->GetBindlessIndex();
            MPC.LinearSamplerIdx         = GetMaterialLinearSampler(View.MipLodBias)->GetBindlessIndex();
            MPC.VertexPoolIdx            = GPUScene.VertexPoolBuffer->GetBindlessIndex();
            MPC.UniqueVertBufIdx         = GPUScene.MeshletUniqueVerticesBuffer->GetBindlessIndex();
            MPC.LocalTriBufIdx           = GPUScene.MeshletLocalTrianglesBuffer->GetBindlessIndex();
            MPC.VisibleListIdx           = DrawArgsBuffer->GetBindlessIndex();
            MPC.VisibleCountIdx          = DrawCountBuffer->GetBindlessIndex();
            MPC.OverrideBufferIdx        = ActiveOverrideIdx;
            MPC.PackViewportWH           = (static_cast<uint32>(View.ViewportSize.X) & 0xFFFFu) |
                                           ((static_cast<uint32>(View.ViewportSize.Y) & 0xFFFFu) << 16u);
            MPC.VisBuffer64Idx           = bUnifiedVisBuffer64 ? ActiveVis64Idx : 0xFFFFFFFFu;

            // Bucket 1: Pure-opaque clusters with full hardware Early-Z (zero discard in PS)
            Cmd.SetGraphicsPipeline(VisMeshOpaquePSO);
            Cmd.SetPushConstants(&MPC, sizeof(MPC));
            Cmd.DrawMeshTasksIndirect(MeshTaskArgsBuffer, 0, 1, sizeof(FGPUDrawMeshTasksIndirectCommand));

            // Bucket 2: Alpha-masked / dither-dissolved clusters only when present in scene
            if (bHasMaskedOrDither)
            {
                Cmd.SetGraphicsPipeline(VisMeshPSO);
                Cmd.SetPushConstants(&MPC, sizeof(MPC));
                Cmd.DrawMeshTasksIndirect(MeshTaskArgsBuffer, 0, 1, sizeof(FGPUDrawMeshTasksIndirectCommand));
            }
            Cmd.EndRendering();
        });
    }
    else
    {
        // Pass 1b: Reset compacted draw args & build 2D DispatchIndirect args (safe for > 65535 clusters)
        Builder.AddPass("GPUDriven_Phase1_ResetCompactArgs", {}, {},
            { { DrawCountH, ERHIAccess::SRVCompute } },
            { { CompactArgsH, ERHIAccess::CopyDst }, { CompactDispatchArgsH, ERHIAccess::UAVCompute } },
            [this](FRDGPassExecuteContext& Ctx)
        {
            auto& Cmd = Ctx.RHICmdList;
            const uint32 InitArgs[4]{ 0u, 1u, 0u, 0u };
            (void)InitArgs;
            Cmd.FillBuffer(CompactedDrawArgsBuffer, 0, 16, 0u);
            Cmd.RHIMemoryBarrier(ERHIAccess::CopyDst, ERHIAccess::CopyDst);
            Cmd.FillBuffer(CompactedDrawArgsBuffer, 4, 4, 1u);

            FCompactPC CPC{};
            CPC.VisibleCountIdx = DrawCountBuffer->GetBindlessIndex();
            CPC.MeshTaskArgsOrVis64Idx = CompactDispatchArgsBuffer->GetBindlessIndex();
            Cmd.SetComputePipeline(BuildCompactDispatchArgsPSO);
            Cmd.SetPushConstants(&CPC, sizeof(CPC));
            Cmd.Dispatch(1u, 1u, 1u);
        });

        // Pass 1c: Compute triangle compaction (DispatchIndirect)
        TArray<FRDGBufferUsage> CompactReads = CullBufReads;
        CompactReads.push_back({ DrawArgsH, ERHIAccess::SRVCompute });
        CompactReads.push_back({ DrawCountH, ERHIAccess::SRVCompute });
        CompactReads.push_back({ CompactDispatchArgsH, ERHIAccess::IndirectArgs });

        Builder.AddPass("GPUDriven_Phase1_Compact", {}, {},
            CompactReads,
            {
                { CompactIdxH,  ERHIAccess::UAVCompute },
                { CompactMetaH, ERHIAccess::UAVCompute },
                { CompactArgsH, ERHIAccess::UAVCompute }
            },
            [this, &GPUScene, View](FRDGPassExecuteContext& Ctx)
        {
            auto& Cmd = Ctx.RHICmdList;
            FCompactPC CPC{};
            std::memcpy(CPC.ViewProj, View.ViewProjMatrix.Data(), sizeof(CPC.ViewProj));
            CPC.InstanceBufferIdx        = GPUScene.InstanceBuffer->GetBindlessIndex();
            CPC.MeshletBufferIdx         = GPUScene.MeshletBuffer->GetBindlessIndex();
            CPC.MeshletInstanceBufferIdx = VisibleClustersBuffer->GetBindlessIndex();
            CPC.VertexPoolIdx            = GPUScene.VertexPoolBuffer->GetBindlessIndex();
            CPC.IndexPoolIdx             = GPUScene.IndexPoolBuffer->GetBindlessIndex();
            CPC.VisibleListIdx           = DrawArgsBuffer->GetBindlessIndex();
            CPC.VisibleCountIdx          = DrawCountBuffer->GetBindlessIndex();
            CPC.CompactedIndexBufIdx     = CompactedIndexBuffer->GetBindlessIndex();
            CPC.CompactedMetaBufIdx      = CompactedMetaBuffer->GetBindlessIndex();
            CPC.CompactedDrawArgsIdx     = CompactedDrawArgsBuffer->GetBindlessIndex();
            CPC.MaterialBufferIdx        = GPUScene.MaterialBuffer->GetBindlessIndex();
            CPC.LinearSamplerIdx         = GetMaterialLinearSampler(View.MipLodBias)->GetBindlessIndex();
            CPC.PackViewportWH           = (static_cast<uint32>(View.ViewportSize.X) & 0xFFFFu) |
                                           ((static_cast<uint32>(View.ViewportSize.Y) & 0xFFFFu) << 16u);
            CPC.OverrideBufferIdx        = (GPUScene.HasActiveDitherOverrides() && GPUScene.GetActiveInstanceOverrideBuffer())
                                           ? GPUScene.GetActiveInstanceOverrideBuffer()->GetBindlessIndex()
                                           : 0xFFFFFFFFu;
            CPC.MaxCompactedTris         = CompactedTriCapacity;
            Cmd.SetComputePipeline(CompactTrianglesPSO);
            Cmd.SetPushConstants(&CPC, sizeof(CPC));
            Cmd.DispatchIndirect(CompactDispatchArgsBuffer, 0);
        });

        // Pass 1d: Indirect raster of compacted triangles
        TArray<FRDGBufferUsage> CompactRasterReads = RasterBufReads;
        CompactRasterReads.push_back({ CompactIdxH,  ERHIAccess::SRVGraphics });
        CompactRasterReads.push_back({ CompactMetaH, ERHIAccess::SRVGraphics });
        CompactRasterReads.push_back({ CompactArgsH, ERHIAccess::IndirectArgs });

        TArray<FRDGTextureUsage> P1CTexWrites = { { Out.SceneDepth, ERHIAccess::DSVWrite } };
        TArray<FRDGBufferUsage> P1CBufWrites;
        if (bUnifiedVisBuffer64 && VisBuffer64H.IsValid())
        {
            P1CBufWrites.push_back({ VisBuffer64H, ERHIAccess::UAVGraphics });
        }
        else
        {
            P1CTexWrites.push_back({ VisBuffer, ERHIAccess::RTV });
        }

        Builder.AddPass("GPUDriven_Phase1_Raster", {},
            P1CTexWrites,
            CompactRasterReads,
            P1CBufWrites,
            [this, VisBuffer, Out, &GPUScene, View, W, H, ActiveVis64Idx](FRDGPassExecuteContext& Ctx)
        {
            auto& Cmd = Ctx.RHICmdList;
            if (bUnifiedVisBuffer64 && VisBuffer64)
            {
                Cmd.RHIMemoryBarrier(ERHIAccess::UAVGraphics, ERHIAccess::CopyDst);
                Cmd.FillBuffer(VisBuffer64, 0, static_cast<uint64>(W) * static_cast<uint64>(H) * sizeof(uint64), 0u);
                Cmd.RHIMemoryBarrier(ERHIAccess::CopyDst, ERHIAccess::UAVGraphics);
            }

            FCompactPC CPC{};
            std::memcpy(CPC.ViewProj, View.ViewProjMatrix.Data(), sizeof(CPC.ViewProj));
            CPC.InstanceBufferIdx        = GPUScene.InstanceBuffer->GetBindlessIndex();
            CPC.MeshletBufferIdx         = GPUScene.MeshletBuffer->GetBindlessIndex();
            CPC.MeshletInstanceBufferIdx = VisibleClustersBuffer->GetBindlessIndex();
            CPC.VertexPoolIdx            = GPUScene.VertexPoolBuffer->GetBindlessIndex();
            CPC.IndexPoolIdx             = GPUScene.IndexPoolBuffer->GetBindlessIndex();
            CPC.VisibleListIdx           = DrawArgsBuffer->GetBindlessIndex();
            CPC.VisibleCountIdx          = DrawCountBuffer->GetBindlessIndex();
            CPC.MeshTaskArgsOrVis64Idx   = bUnifiedVisBuffer64 ? ActiveVis64Idx : 0xFFFFFFFFu;
            CPC.CompactedIndexBufIdx     = CompactedIndexBuffer->GetBindlessIndex();
            CPC.CompactedMetaBufIdx      = CompactedMetaBuffer->GetBindlessIndex();
            CPC.CompactedDrawArgsIdx     = CompactedDrawArgsBuffer->GetBindlessIndex();
            CPC.MaterialBufferIdx        = GPUScene.MaterialBuffer->GetBindlessIndex();
            CPC.LinearSamplerIdx         = GetMaterialLinearSampler(View.MipLodBias)->GetBindlessIndex();
            CPC.PackViewportWH           = (static_cast<uint32>(View.ViewportSize.X) & 0xFFFFu) |
                                           ((static_cast<uint32>(View.ViewportSize.Y) & 0xFFFFu) << 16u);
            CPC.OverrideBufferIdx        = (GPUScene.HasActiveDitherOverrides() && GPUScene.GetActiveInstanceOverrideBuffer())
                                           ? GPUScene.GetActiveInstanceOverrideBuffer()->GetBindlessIndex()
                                           : 0xFFFFFFFFu;
            CPC.MaxCompactedTris         = CompactedTriCapacity;

            FRHIRenderingInfo Info;
            Info.RenderArea = View.ViewportSize;
            if (!bUnifiedVisBuffer64)
            {
                Info.ColorAttachments = {
                    { Ctx.GetTexture(VisBuffer), ELoadOp::Clear, EStoreOp::Store, FLinearColor(0, 0, 0, 0) }
                };
            }
            Info.DepthAttachment = { Ctx.GetTexture(Out.SceneDepth), ELoadOp::Clear, EStoreOp::Store, 0.0f };

            Cmd.BeginRendering(Info);
            Cmd.SetViewport(0, 0, static_cast<float>(View.ViewportSize.X), static_cast<float>(View.ViewportSize.Y));
            Cmd.SetScissor(0, 0, static_cast<uint32>(View.ViewportSize.X), static_cast<uint32>(View.ViewportSize.Y));
            Cmd.SetGraphicsPipeline((!GPUScene.HasMaskedOrDitheredVisibility() && CompactVisRasterOpaquePSO) ? CompactVisRasterOpaquePSO : CompactVisRasterPSO);
            Cmd.SetPushConstants(&CPC, sizeof(CPC));
            Cmd.DrawIndirect(CompactedDrawArgsBuffer, 0, 1, 16);
            Cmd.EndRendering();
        });
    }

    // ------------------------------------------------------------------------
    // Pass 1e/1f: Phase 1 Nanite Compute SW Rasterizer + HW Merge
    // ------------------------------------------------------------------------
    if (bSWEnabled && VisBuffer64)
    {
        TArray<FRDGBufferUsage> SWRasterReads = CullBufReads;
        SWRasterReads.push_back({ VisClustersH, ERHIAccess::SRVCompute });
        SWRasterReads.push_back({ SWListH, ERHIAccess::SRVCompute });
        SWRasterReads.push_back({ SWCntH, ERHIAccess::SRVCompute });

        Builder.AddPass("GPUDriven_Phase1_SWRaster", {}, {},
            SWRasterReads,
            {
                { SWDispatchArgsH, ERHIAccess::UAVCompute },
                { VisBuffer64H,    ERHIAccess::UAVCompute }
            },
            [this, &GPUScene, View, W, H](FRDGPassExecuteContext& Ctx)
        {
            auto& Cmd = Ctx.RHICmdList;
            // In unified VisBuffer64 mode, Phase 1 HW raster already cleared & populated VisBuffer64;
            // SW raster accumulates onto it directly via InterlockedMax64.
            if (!bUnifiedVisBuffer64)
            {
                Cmd.RHIMemoryBarrier(ERHIAccess::UAVCompute | ERHIAccess::SRVCompute | ERHIAccess::SRVGraphics, ERHIAccess::CopyDst);
                Cmd.FillBuffer(VisBuffer64, 0, static_cast<uint64>(W) * static_cast<uint64>(H) * sizeof(uint64), 0u);
            }

            FHierarchyCullPC ArgsPC{};
            ArgsPC.CountInBufIdx    = SWClusterCountBuffer->GetBindlessIndex();
            ArgsPC.QueueOutBufIdx   = SWDispatchArgsBuffer->GetBindlessIndex();
            ArgsPC.MaxQueueCapacity = HierarchyQueueCapacity;
            ArgsPC.Flags            = 32u; // bOneGroupPerItem (128 threads = 1 SW cluster)
            Cmd.SetComputePipeline(BuildDispatchArgsPSO);
            Cmd.SetPushConstants(&ArgsPC, sizeof(ArgsPC));
            Cmd.Dispatch(1u, 1u, 1u);

            Cmd.TransitionBuffer(SWDispatchArgsBuffer, ERHIAccess::UAVCompute, ERHIAccess::IndirectArgs);
            Cmd.RHIMemoryBarrier(ERHIAccess::CopyDst | ERHIAccess::UAVCompute, ERHIAccess::UAVCompute);

            FNaniteSWRasterPC SWPC{};
            std::memcpy(SWPC.ViewProj, View.ViewProjMatrix.Data(), sizeof(SWPC.ViewProj));
            SWPC.InstanceBufferIdx     = GPUScene.InstanceBuffer->GetBindlessIndex();
            SWPC.MeshletBufferIdx      = GPUScene.MeshletBuffer->GetBindlessIndex();
            SWPC.VisibleClustersBufIdx = VisibleClustersBuffer->GetBindlessIndex();
            SWPC.VertexPoolIdx         = GPUScene.VertexPoolBuffer->GetBindlessIndex();
            SWPC.UniqueVertBufIdx      = GPUScene.MeshletUniqueVerticesBuffer->GetBindlessIndex();
            SWPC.LocalTriBufIdx        = GPUScene.MeshletLocalTrianglesBuffer->GetBindlessIndex();
            SWPC.SWClusterListIdx      = SWClusterListBuffer->GetBindlessIndex();
            SWPC.SWClusterCountIdx     = SWClusterCountBuffer->GetBindlessIndex();
            SWPC.VisBuffer64Idx        = VisBuffer64->GetBindlessIndex();
            SWPC.ViewportWidth         = W;
            SWPC.ViewportHeight        = H;
            SWPC.EarlyHiZTexIdx        = 0xFFFFFFFFu;
            SWPC.HiZWidth              = HiZWidth;
            SWPC.HiZHeight             = HiZHeight;
            SWPC.bEnableEarlyHiZ       = 0u;
            Cmd.SetComputePipeline(NaniteSWRasterPSO);
            Cmd.SetPushConstants(&SWPC, sizeof(SWPC));
            Cmd.DispatchIndirect(SWDispatchArgsBuffer, 0);

            Cmd.TransitionBuffer(SWDispatchArgsBuffer, ERHIAccess::IndirectArgs, ERHIAccess::UAVCompute);
        });

        // Zero-MergeSW: VisBuffer64 is consumed directly by HiZMip0CS & VisibilityResolve!
    }

    // ------------------------------------------------------------------------
    // Pass 2: Build Phase 1 Hi-Z Pyramid (reads unified VisBuffer64 directly!)
    // ------------------------------------------------------------------------
    TArray<FRDGTextureUsage> HiZP1TexReads;
    if (!bUnifiedVisBuffer64) HiZP1TexReads.push_back({ Out.SceneDepth, ERHIAccess::SRVCompute });
    TArray<FRDGBufferUsage> HiZP1BufReads;
    if (VisBuffer64H.IsValid()) HiZP1BufReads.push_back({ VisBuffer64H, ERHIAccess::SRVCompute });
    Builder.AddPass("GPUDriven_BuildHiZ_Phase1",
        HiZP1TexReads,
        { { CurrHiZHandle, ERHIAccess::UAVCompute } },
        HiZP1BufReads,
        {},
        [this, RecordHiZBuild, Out, CurrHiZHandle](FRDGPassExecuteContext& Ctx)
    {
        RecordHiZBuild(Ctx.RHICmdList, bUnifiedVisBuffer64 ? FRHITextureRef{} : Ctx.GetTexture(Out.SceneDepth), Ctx.GetTexture(CurrHiZHandle));
    });

    // Cross-Queue Overlap: Fork AsyncCompute early VSM 16K page marking right after Phase 1 Hi-Z,
    // running concurrently with Graphics Phase 2 Disocclusion Culling & Rasterization!
    if (AsyncEarlyVSMPass && SceneForSync)
    {
        AsyncEarlyVSMPass->AddAsyncEarlyHiZPageMarkToRDG(Builder, CurrHiZHandle, *SceneForSync, View, FrameIndex);
    }

    // ------------------------------------------------------------------------
    // Pass 3a: Phase 2 Disocclusion Culling (skipped when no PrevHiZ, e.g. frame 0)
    // ------------------------------------------------------------------------
    if (bUsePrevHiZ)
    {
        if (Phase2InstanceCullPSO && InitPersistentQueuePSO && PersistentHierarchyCullPSO && PersistentQueueStateBuffer)
        {
            Builder.AddPass("GPUDriven_Phase2_InstanceDisocclusionExpand",
                { { CurrHiZHandle, ERHIAccess::SRVCompute } },
                {},
                CullBufReads,
                {
                    { OccInstListH,    ERHIAccess::SRVCompute },
                    { OccInstCntH,     ERHIAccess::SRVCompute },
                    { NodeQueue0H,     ERHIAccess::UAVCompute },
                    { NodeCount0H,     ERHIAccess::UAVCompute },
                    { PersQueueStateH, ERHIAccess::UAVCompute },
                    { CandClusterH,    ERHIAccess::UAVCompute },
                    { CandClusterCntH, ERHIAccess::UAVCompute },
                    { DispatchArgsH,   ERHIAccess::UAVCompute },
                    { OccListH,        ERHIAccess::UAVCompute },
                    { OccCntH,         ERHIAccess::UAVCompute },
                    { DrawArgsH,       ERHIAccess::UAVCompute },
                    { DrawCountH,      ERHIAccess::UAVCompute },
                    { VisClustersH,    ERHIAccess::UAVCompute },
                    { VisClusterCntH,  ERHIAccess::UAVCompute },
                    { SWListH,         ERHIAccess::UAVCompute },
                    { SWCntH,          ERHIAccess::UAVCompute }
                },
                [this, CurrHiZHandle, &GPUScene, ActiveCamBuf, SceneInstCount, HiZW, HiZH, MipCount, ProjScaleY](FRDGPassExecuteContext& Ctx)
                {
                    auto& Cmd = Ctx.RHICmdList;
                    Cmd.RHIMemoryBarrier(ERHIAccess::UAVCompute | ERHIAccess::CopySrc | ERHIAccess::CopyDst, ERHIAccess::CopyDst);
                    Cmd.FillBuffer(CandidateNodeQueueBuffers[0], 0, static_cast<uint64>(HierarchyQueueCapacity) * sizeof(FGPUCandidateNode), 0xFFFFFFFFu);
                    Cmd.FillBuffer(CandidateNodeCountBuffers[0], 0, 4, 0);
                    Cmd.FillBuffer(CandidateClusterCountBuffer, 0, 4, 0);
                    Cmd.RHIMemoryBarrier(ERHIAccess::CopyDst, ERHIAccess::UAVCompute);

                    // 1. Re-test occluded whole instances against Phase 1 Hi-Z
                    FHierarchyCullPC P2IPC{};
                    P2IPC.CameraBufferIdx    = ActiveCamBuf->GetBindlessIndex();
                    P2IPC.InstanceBufferIdx  = GPUScene.InstanceBuffer->GetBindlessIndex();
                    P2IPC.InstanceRootBufIdx = GPUScene.InstanceBVHRootBuffer->GetBindlessIndex();
                    P2IPC.QueueInBufIdx      = OccludedInstanceListBuffer->GetBindlessIndex();
                    P2IPC.CountInBufIdx      = OccludedInstanceCountBuffer->GetBindlessIndex();
                    P2IPC.QueueOutBufIdx     = CandidateNodeQueueBuffers[0]->GetBindlessIndex();
                    P2IPC.CountOutBufIdx     = CandidateNodeCountBuffers[0]->GetBindlessIndex();
                    P2IPC.HiZTexIdx          = Ctx.GetTexture(CurrHiZHandle)->GetBindlessIndex();
                    P2IPC.SamplerIdx         = NearestClampSampler->GetBindlessIndex();
                    P2IPC.HiZWidth           = HiZW;
                    P2IPC.HiZHeight          = HiZH;
                    P2IPC.HiZMipCount        = MipCount;
                    P2IPC.MaxQueueCapacity   = HierarchyQueueCapacity;
                    Cmd.SetComputePipeline(Phase2InstanceCullPSO);
                    Cmd.SetPushConstants(&P2IPC, sizeof(P2IPC));
                    Cmd.Dispatch(( std::max(1u, SceneInstCount) + 63u ) / 64u, 1u, 1u);
                    Cmd.RHIMemoryBarrier(ERHIAccess::UAVCompute, ERHIAccess::UAVCompute);

                    // 2. Drain BVH of newly disoccluded instances via single-dispatch Persistent Threads queue into CandidateClusterBuffer
                    FHierarchyCullPC InitPC{};
                    InitPC.CountInBufIdx    = CandidateNodeCountBuffers[0]->GetBindlessIndex();
                    InitPC.CountOutBufIdx   = PersistentQueueStateBuffer->GetBindlessIndex();
                    InitPC.MaxQueueCapacity = HierarchyQueueCapacity;
                    Cmd.SetComputePipeline(InitPersistentQueuePSO);
                    Cmd.SetPushConstants(&InitPC, sizeof(InitPC));
                    Cmd.Dispatch(1u, 1u, 1u);
                    Cmd.RHIMemoryBarrier(ERHIAccess::UAVCompute, ERHIAccess::UAVCompute);

                    FHierarchyCullPC PersPC{};
                    PersPC.CameraBufferIdx     = ActiveCamBuf->GetBindlessIndex();
                    PersPC.InstanceBufferIdx   = GPUScene.InstanceBuffer->GetBindlessIndex();
                    PersPC.BVHNodeBufferIdx    = GPUScene.BVHNodeBuffer->GetBindlessIndex();
                    PersPC.QueueInBufIdx       = CandidateNodeQueueBuffers[0]->GetBindlessIndex();
                    PersPC.CountOutBufIdx      = PersistentQueueStateBuffer->GetBindlessIndex();
                    PersPC.DrawArgsBufIdx      = OccludedListBuffer->GetBindlessIndex();
                    PersPC.DrawCountBufIdx     = OccludedCountBuffer->GetBindlessIndex();
                    PersPC.MaxQueueCapacity    = HierarchyQueueCapacity;
                    PersPC.PixelErrorThreshold    = 1.0f;
                    PersPC.ProjScaleY             = ProjScaleY;
                    PersPC.ClusterPageTableBufIdx = GPUScene.HasVirtualClusterPages() ? GPUScene.ClusterPageTableBuffer->GetBindlessIndex()   : 0xFFFFFFFFu;
                    PersPC.MeshletPageMapBufIdx   = GPUScene.HasVirtualClusterPages() ? GPUScene.MeshletVirtualPageBuffer->GetBindlessIndex() : 0xFFFFFFFFu;
                    PersPC.PageFaultQueueBufIdx   = GPUScene.HasVirtualClusterPages() ? GPUScene.PageFaultQueueBuffer->GetBindlessIndex()     : 0xFFFFFFFFu;
                    PersPC.PageFaultCountBufIdx   = GPUScene.HasVirtualClusterPages() ? GPUScene.PageFaultCountBuffer->GetBindlessIndex()     : 0xFFFFFFFFu;
                    Cmd.SetComputePipeline(PersistentHierarchyCullPSO);
                    Cmd.SetPushConstants(&PersPC, sizeof(PersPC));
                    Cmd.Dispatch(std::clamp((SceneInstCount + 31u) / 32u, 16u, 32u), 1u, 1u);
                });
        }

        Builder.AddPass("GPUDriven_Phase2_ClusterCull",
        { { CurrHiZHandle, ERHIAccess::SRVCompute } },
        {},
        CullBufReads,
        {
            { OccListH,      ERHIAccess::SRVCompute },
            { OccCntH,       ERHIAccess::SRVCompute },
            { DispatchArgsH,  ERHIAccess::UAVCompute },
            { DrawArgsH,      ERHIAccess::UAVCompute },
            { DrawCountH,     ERHIAccess::UAVCompute },
            { VisClustersH,   ERHIAccess::UAVCompute },
            { VisClusterCntH, ERHIAccess::UAVCompute },
            { SWListH,        ERHIAccess::UAVCompute },
            { SWCntH,         ERHIAccess::UAVCompute }
        },
        [this, CurrHiZHandle, &GPUScene, ActiveCamBuf, bSWEnabled, HiZW, HiZH, MipCount, ProjScaleY](FRDGPassExecuteContext& Ctx)
    {
        auto& Cmd = Ctx.RHICmdList;

        Cmd.FillBuffer(DrawCountBuffer, 0, 4, 0);
        Cmd.FillBuffer(SWClusterCountBuffer, 0, 4, 0);
        Cmd.RHIMemoryBarrier(ERHIAccess::CopyDst, ERHIAccess::UAVCompute);

        FHierarchyCullPC ArgsPC{};
        ArgsPC.CountInBufIdx    = OccludedCountBuffer->GetBindlessIndex();
        ArgsPC.QueueOutBufIdx   = IndirectDispatchArgsBuffer->GetBindlessIndex();
        ArgsPC.MaxQueueCapacity = HierarchyQueueCapacity;
        Cmd.SetComputePipeline(BuildDispatchArgsPSO);
        Cmd.SetPushConstants(&ArgsPC, sizeof(ArgsPC));
        Cmd.Dispatch(1u, 1u, 1u);

        Cmd.TransitionBuffer(IndirectDispatchArgsBuffer, ERHIAccess::UAVCompute, ERHIAccess::IndirectArgs);
        Cmd.RHIMemoryBarrier(ERHIAccess::UAVCompute, ERHIAccess::UAVCompute);

        const uint32 ActiveOverrideIdx = (GPUScene.HasActiveDitherOverrides() && GPUScene.GetActiveInstanceOverrideBuffer())
                                         ? GPUScene.GetActiveInstanceOverrideBuffer()->GetBindlessIndex()
                                         : 0xFFFFFFFFu;

        FHierarchyCullPC PC{};
        PC.CameraBufferIdx           = ActiveCamBuf->GetBindlessIndex();
        PC.InstanceBufferIdx         = GPUScene.InstanceBuffer->GetBindlessIndex();
        PC.MeshletBufferIdx          = GPUScene.MeshletBuffer->GetBindlessIndex();
        PC.ClusterLODInfoBufIdx      = GPUScene.ClusterLODInfoBuffer->GetBindlessIndex();
        PC.PixelErrorThreshold       = 1.0f;
        PC.QueueInBufIdx             = OccludedListBuffer->GetBindlessIndex();
        PC.CountInBufIdx             = OccludedCountBuffer->GetBindlessIndex();
        PC.QueueOutBufIdx            = SWClusterListBuffer->GetBindlessIndex();
        PC.CountOutBufIdx            = SWClusterCountBuffer->GetBindlessIndex();
        PC.DrawArgsBufIdx            = DrawArgsBuffer->GetBindlessIndex();
        PC.DrawCountBufIdx           = DrawCountBuffer->GetBindlessIndex();
        PC.VisibleClustersBufIdx     = VisibleClustersBuffer->GetBindlessIndex();
        PC.VisibleClusterCountBufIdx = VisibleClusterCountBuffer->GetBindlessIndex();
        PC.SWPixelThreshold          = 32.0f;
        PC.OverrideBufferIdx         = ActiveOverrideIdx;
        PC.HiZTexIdx                 = Ctx.GetTexture(CurrHiZHandle)->GetBindlessIndex();
        PC.SamplerIdx                = NearestClampSampler->GetBindlessIndex();
        PC.MaxQueueCapacity          = HierarchyQueueCapacity;
        PC.ProjScaleY                = ProjScaleY;
        PC.HiZWidth                  = HiZW;
        PC.HiZHeight                 = HiZH;
        PC.HiZMipCount               = MipCount;
        PC.Flags                     = bSWEnabled ? 16u : 0u;

        Cmd.SetComputePipeline(Phase2ClusterCullPSO);
        Cmd.SetPushConstants(&PC, sizeof(PC));
        Cmd.DispatchIndirect(IndirectDispatchArgsBuffer, 0);

        Cmd.TransitionBuffer(IndirectDispatchArgsBuffer, ERHIAccess::IndirectArgs, ERHIAccess::UAVCompute);
    });

    if (ActiveReadbackBuf)
    {
        Builder.AddPass("GPUDriven_Phase2_Readback", {}, {},
            { { DrawCountH, ERHIAccess::CopySrc } },
            {},
            [this, ActiveReadbackBuf](FRDGPassExecuteContext& Ctx)
        {
            Ctx.RHICmdList.CopyBuffer(DrawCountBuffer, 0, ActiveReadbackBuf, 4, 4);
        }, /*bNeverCull=*/true);
    }

    if (bMeshNow)
    {
        Builder.AddPass("GPUDriven_Phase2_BuildMeshArgs", {}, {},
            { { DrawCountH, ERHIAccess::SRVCompute } },
            { { MeshTaskArgsH, ERHIAccess::UAVCompute } },
            [this](FRDGPassExecuteContext& Ctx)
        {
            auto& Cmd = Ctx.RHICmdList;
            FCompactPC CPC{};
            CPC.VisibleCountIdx = DrawCountBuffer->GetBindlessIndex();
            CPC.MeshTaskArgsOrVis64Idx = MeshTaskArgsBuffer->GetBindlessIndex();
            Cmd.SetComputePipeline(BuildMeshTaskArgsPSO);
            Cmd.SetPushConstants(&CPC, sizeof(CPC));
            Cmd.Dispatch(1u, 1u, 1u);
        });

        TArray<FRDGBufferUsage> MeshReads = RasterBufReads;
        MeshReads.push_back({ DrawArgsH, ERHIAccess::SRVTaskMesh });
        MeshReads.push_back({ DrawCountH, ERHIAccess::SRVTaskMesh });
        MeshReads.push_back({ MeshTaskArgsH, ERHIAccess::IndirectArgs });

        TArray<FRDGTextureUsage> P2TexWrites = { { Out.SceneDepth, ERHIAccess::DSVWrite } };
        TArray<FRDGBufferUsage> P2BufWrites;
        if (bUnifiedVisBuffer64 && VisBuffer64H.IsValid())
        {
            P2BufWrites.push_back({ VisBuffer64H, ERHIAccess::UAVGraphics });
        }
        else
        {
            P2TexWrites.push_back({ VisBuffer, ERHIAccess::RTV });
        }

        Builder.AddPass("GPUDriven_Phase2_Disocclusion", {},
            P2TexWrites,
            MeshReads,
            P2BufWrites,
            [this, VisBuffer, Out, &GPUScene, View, ActiveVis64Idx](FRDGPassExecuteContext& Ctx)
        {
            auto& Cmd = Ctx.RHICmdList;
            FRHIRenderingInfo Info;
            Info.RenderArea = View.ViewportSize;
            if (!bUnifiedVisBuffer64)
            {
                Info.ColorAttachments = {
                    { Ctx.GetTexture(VisBuffer), ELoadOp::Load, EStoreOp::Store }
                };
            }
            Info.DepthAttachment = { Ctx.GetTexture(Out.SceneDepth), ELoadOp::Load, EStoreOp::Store, 0.0f };

            const bool bHasMaskedOrDither = GPUScene.HasMaskedOrDitheredVisibility();
            const uint32 ActiveOverrideIdx = (GPUScene.HasActiveDitherOverrides() && GPUScene.GetActiveInstanceOverrideBuffer())
                                             ? GPUScene.GetActiveInstanceOverrideBuffer()->GetBindlessIndex()
                                             : 0xFFFFFFFFu;

            Cmd.BeginRendering(Info);
            Cmd.SetViewport(0, 0, static_cast<float>(View.ViewportSize.X), static_cast<float>(View.ViewportSize.Y));
            Cmd.SetScissor(0, 0, static_cast<uint32>(View.ViewportSize.X), static_cast<uint32>(View.ViewportSize.Y));

            FMeshVisPC MPC{};
            std::memcpy(MPC.ViewProj, View.ViewProjMatrix.Data(), sizeof(MPC.ViewProj));
            MPC.InstanceBufferIdx        = GPUScene.InstanceBuffer->GetBindlessIndex();
            MPC.MeshletBufferIdx         = GPUScene.MeshletBuffer->GetBindlessIndex();
            MPC.MeshletInstanceBufferIdx = VisibleClustersBuffer->GetBindlessIndex();
            MPC.MaterialBufferIdx        = GPUScene.MaterialBuffer->GetBindlessIndex();
            MPC.LinearSamplerIdx         = GetMaterialLinearSampler(View.MipLodBias)->GetBindlessIndex();
            MPC.VertexPoolIdx            = GPUScene.VertexPoolBuffer->GetBindlessIndex();
            MPC.UniqueVertBufIdx         = GPUScene.MeshletUniqueVerticesBuffer->GetBindlessIndex();
            MPC.LocalTriBufIdx           = GPUScene.MeshletLocalTrianglesBuffer->GetBindlessIndex();
            MPC.VisibleListIdx           = DrawArgsBuffer->GetBindlessIndex();
            MPC.VisibleCountIdx          = DrawCountBuffer->GetBindlessIndex();
            MPC.OverrideBufferIdx        = ActiveOverrideIdx;
            MPC.PackViewportWH           = (static_cast<uint32>(View.ViewportSize.X) & 0xFFFFu) |
                                           ((static_cast<uint32>(View.ViewportSize.Y) & 0xFFFFu) << 16u);
            MPC.VisBuffer64Idx           = bUnifiedVisBuffer64 ? ActiveVis64Idx : 0xFFFFFFFFu;

            // Bucket 1: Pure-opaque clusters with full hardware Early-Z (zero discard in PS)
            Cmd.SetGraphicsPipeline(VisMeshOpaquePSO);
            Cmd.SetPushConstants(&MPC, sizeof(MPC));
            Cmd.DrawMeshTasksIndirect(MeshTaskArgsBuffer, 0, 1, sizeof(FGPUDrawMeshTasksIndirectCommand));

            // Bucket 2: Alpha-masked / dither-dissolved clusters only when present in scene
            if (bHasMaskedOrDither)
            {
                Cmd.SetGraphicsPipeline(VisMeshPSO);
                Cmd.SetPushConstants(&MPC, sizeof(MPC));
                Cmd.DrawMeshTasksIndirect(MeshTaskArgsBuffer, 0, 1, sizeof(FGPUDrawMeshTasksIndirectCommand));
            }
            Cmd.EndRendering();
        });
    }
    else
    {
        Builder.AddPass("GPUDriven_Phase2_ResetCompactArgs", {}, {},
            { { DrawCountH, ERHIAccess::SRVCompute } },
            { { CompactArgsH, ERHIAccess::CopyDst }, { CompactDispatchArgsH, ERHIAccess::UAVCompute } },
            [this](FRDGPassExecuteContext& Ctx)
        {
            auto& Cmd = Ctx.RHICmdList;
            const uint32 InitArgs[4]{ 0u, 1u, 0u, 0u };
            (void)InitArgs;
            Cmd.FillBuffer(CompactedDrawArgsBuffer, 0, 16, 0u);
            Cmd.RHIMemoryBarrier(ERHIAccess::CopyDst, ERHIAccess::CopyDst);
            Cmd.FillBuffer(CompactedDrawArgsBuffer, 4, 4, 1u);

            FCompactPC CPC{};
            CPC.VisibleCountIdx = DrawCountBuffer->GetBindlessIndex();
            CPC.MeshTaskArgsOrVis64Idx = CompactDispatchArgsBuffer->GetBindlessIndex();
            Cmd.SetComputePipeline(BuildCompactDispatchArgsPSO);
            Cmd.SetPushConstants(&CPC, sizeof(CPC));
            Cmd.Dispatch(1u, 1u, 1u);
        });

        TArray<FRDGBufferUsage> CompactReads = CullBufReads;
        CompactReads.push_back({ DrawArgsH, ERHIAccess::SRVCompute });
        CompactReads.push_back({ DrawCountH, ERHIAccess::SRVCompute });
        CompactReads.push_back({ CompactDispatchArgsH, ERHIAccess::IndirectArgs });

        Builder.AddPass("GPUDriven_Phase2_Compact", {}, {},
            CompactReads,
            {
                { CompactIdxH,  ERHIAccess::UAVCompute },
                { CompactMetaH, ERHIAccess::UAVCompute },
                { CompactArgsH, ERHIAccess::UAVCompute }
            },
            [this, &GPUScene, View](FRDGPassExecuteContext& Ctx)
        {
            auto& Cmd = Ctx.RHICmdList;
            FCompactPC CPC{};
            std::memcpy(CPC.ViewProj, View.ViewProjMatrix.Data(), sizeof(CPC.ViewProj));
            CPC.InstanceBufferIdx        = GPUScene.InstanceBuffer->GetBindlessIndex();
            CPC.MeshletBufferIdx         = GPUScene.MeshletBuffer->GetBindlessIndex();
            CPC.MeshletInstanceBufferIdx = VisibleClustersBuffer->GetBindlessIndex();
            CPC.VertexPoolIdx            = GPUScene.VertexPoolBuffer->GetBindlessIndex();
            CPC.IndexPoolIdx             = GPUScene.IndexPoolBuffer->GetBindlessIndex();
            CPC.VisibleListIdx           = DrawArgsBuffer->GetBindlessIndex();
            CPC.VisibleCountIdx          = DrawCountBuffer->GetBindlessIndex();
            CPC.CompactedIndexBufIdx     = CompactedIndexBuffer->GetBindlessIndex();
            CPC.CompactedMetaBufIdx      = CompactedMetaBuffer->GetBindlessIndex();
            CPC.CompactedDrawArgsIdx     = CompactedDrawArgsBuffer->GetBindlessIndex();
            CPC.MaterialBufferIdx        = GPUScene.MaterialBuffer->GetBindlessIndex();
            CPC.LinearSamplerIdx         = GetMaterialLinearSampler(View.MipLodBias)->GetBindlessIndex();
            CPC.PackViewportWH           = (static_cast<uint32>(View.ViewportSize.X) & 0xFFFFu) |
                                           ((static_cast<uint32>(View.ViewportSize.Y) & 0xFFFFu) << 16u);
            CPC.OverrideBufferIdx        = (GPUScene.HasActiveDitherOverrides() && GPUScene.GetActiveInstanceOverrideBuffer())
                                           ? GPUScene.GetActiveInstanceOverrideBuffer()->GetBindlessIndex()
                                           : 0xFFFFFFFFu;
            CPC.MaxCompactedTris         = CompactedTriCapacity;
            Cmd.SetComputePipeline(CompactTrianglesPSO);
            Cmd.SetPushConstants(&CPC, sizeof(CPC));
            Cmd.DispatchIndirect(CompactDispatchArgsBuffer, 0);
        });

        TArray<FRDGBufferUsage> CompactRasterReads = RasterBufReads;
        CompactRasterReads.push_back({ CompactIdxH,  ERHIAccess::SRVGraphics });
        CompactRasterReads.push_back({ CompactMetaH, ERHIAccess::SRVGraphics });
        CompactRasterReads.push_back({ CompactArgsH, ERHIAccess::IndirectArgs });

        TArray<FRDGTextureUsage> P2CTexWrites = { { Out.SceneDepth, ERHIAccess::DSVWrite } };
        TArray<FRDGBufferUsage> P2CBufWrites;
        if (bUnifiedVisBuffer64 && VisBuffer64H.IsValid())
        {
            P2CBufWrites.push_back({ VisBuffer64H, ERHIAccess::UAVGraphics });
        }
        else
        {
            P2CTexWrites.push_back({ VisBuffer, ERHIAccess::RTV });
        }

        Builder.AddPass("GPUDriven_Phase2_Disocclusion", {},
            P2CTexWrites,
            CompactRasterReads,
            P2CBufWrites,
            [this, VisBuffer, Out, &GPUScene, View, ActiveVis64Idx](FRDGPassExecuteContext& Ctx)
        {
            auto& Cmd = Ctx.RHICmdList;
            FCompactPC CPC{};
            std::memcpy(CPC.ViewProj, View.ViewProjMatrix.Data(), sizeof(CPC.ViewProj));
            CPC.InstanceBufferIdx        = GPUScene.InstanceBuffer->GetBindlessIndex();
            CPC.MeshletBufferIdx         = GPUScene.MeshletBuffer->GetBindlessIndex();
            CPC.MeshletInstanceBufferIdx = VisibleClustersBuffer->GetBindlessIndex();
            CPC.VertexPoolIdx            = GPUScene.VertexPoolBuffer->GetBindlessIndex();
            CPC.IndexPoolIdx             = GPUScene.IndexPoolBuffer->GetBindlessIndex();
            CPC.VisibleListIdx           = DrawArgsBuffer->GetBindlessIndex();
            CPC.VisibleCountIdx          = DrawCountBuffer->GetBindlessIndex();
            CPC.MeshTaskArgsOrVis64Idx   = bUnifiedVisBuffer64 ? ActiveVis64Idx : 0xFFFFFFFFu;
            CPC.CompactedIndexBufIdx     = CompactedIndexBuffer->GetBindlessIndex();
            CPC.CompactedMetaBufIdx      = CompactedMetaBuffer->GetBindlessIndex();
            CPC.CompactedDrawArgsIdx     = CompactedDrawArgsBuffer->GetBindlessIndex();
            CPC.MaterialBufferIdx        = GPUScene.MaterialBuffer->GetBindlessIndex();
            CPC.LinearSamplerIdx         = GetMaterialLinearSampler(View.MipLodBias)->GetBindlessIndex();
            CPC.PackViewportWH           = (static_cast<uint32>(View.ViewportSize.X) & 0xFFFFu) |
                                           ((static_cast<uint32>(View.ViewportSize.Y) & 0xFFFFu) << 16u);
            CPC.OverrideBufferIdx        = (GPUScene.HasActiveDitherOverrides() && GPUScene.GetActiveInstanceOverrideBuffer())
                                           ? GPUScene.GetActiveInstanceOverrideBuffer()->GetBindlessIndex()
                                           : 0xFFFFFFFFu;
            CPC.MaxCompactedTris         = CompactedTriCapacity;

            FRHIRenderingInfo Info;
            Info.RenderArea = View.ViewportSize;
            if (!bUnifiedVisBuffer64)
            {
                Info.ColorAttachments = {
                    { Ctx.GetTexture(VisBuffer), ELoadOp::Load, EStoreOp::Store }
                };
            }
            Info.DepthAttachment = { Ctx.GetTexture(Out.SceneDepth), ELoadOp::Load, EStoreOp::Store, 0.0f };

            Cmd.BeginRendering(Info);
            Cmd.SetViewport(0, 0, static_cast<float>(View.ViewportSize.X), static_cast<float>(View.ViewportSize.Y));
            Cmd.SetScissor(0, 0, static_cast<uint32>(View.ViewportSize.X), static_cast<uint32>(View.ViewportSize.Y));
            Cmd.SetGraphicsPipeline((!GPUScene.HasMaskedOrDitheredVisibility() && CompactVisRasterOpaquePSO) ? CompactVisRasterOpaquePSO : CompactVisRasterPSO);
            Cmd.SetPushConstants(&CPC, sizeof(CPC));
            Cmd.DrawIndirect(CompactedDrawArgsBuffer, 0, 1, 16);
            Cmd.EndRendering();
        });
    }

    // Phase 2 Nanite Compute SW Rasterizer + HW Merge
    if (bSWEnabled && VisBuffer64)
    {
        TArray<FRDGBufferUsage> SWRasterReads = CullBufReads;
        SWRasterReads.push_back({ VisClustersH, ERHIAccess::SRVCompute });
        SWRasterReads.push_back({ SWListH, ERHIAccess::SRVCompute });
        SWRasterReads.push_back({ SWCntH, ERHIAccess::SRVCompute });

        Builder.AddPass("GPUDriven_Phase2_SWRaster",
            { { CurrHiZHandle, ERHIAccess::SRVCompute } },
            {},
            SWRasterReads,
            {
                { SWDispatchArgsH, ERHIAccess::UAVCompute },
                { VisBuffer64H,    ERHIAccess::UAVCompute }
            },
            [this, CurrHiZHandle, &GPUScene, View, W, H, HiZW, HiZH](FRDGPassExecuteContext& Ctx)
        {
            auto& Cmd = Ctx.RHICmdList;
            // Accumulate Phase 2 disoccluded SW micro-clusters directly onto Phase 1 VisBuffer64 via InterlockedMax64!

            FHierarchyCullPC ArgsPC{};
            ArgsPC.CountInBufIdx    = SWClusterCountBuffer->GetBindlessIndex();
            ArgsPC.QueueOutBufIdx   = SWDispatchArgsBuffer->GetBindlessIndex();
            ArgsPC.MaxQueueCapacity = HierarchyQueueCapacity;
            ArgsPC.Flags            = 32u;
            Cmd.SetComputePipeline(BuildDispatchArgsPSO);
            Cmd.SetPushConstants(&ArgsPC, sizeof(ArgsPC));
            Cmd.Dispatch(1u, 1u, 1u);

            Cmd.TransitionBuffer(SWDispatchArgsBuffer, ERHIAccess::UAVCompute, ERHIAccess::IndirectArgs);
            Cmd.RHIMemoryBarrier(ERHIAccess::UAVCompute, ERHIAccess::UAVCompute);

            FNaniteSWRasterPC SWPC{};
            std::memcpy(SWPC.ViewProj, View.ViewProjMatrix.Data(), sizeof(SWPC.ViewProj));
            SWPC.InstanceBufferIdx     = GPUScene.InstanceBuffer->GetBindlessIndex();
            SWPC.MeshletBufferIdx      = GPUScene.MeshletBuffer->GetBindlessIndex();
            SWPC.VisibleClustersBufIdx = VisibleClustersBuffer->GetBindlessIndex();
            SWPC.VertexPoolIdx         = GPUScene.VertexPoolBuffer->GetBindlessIndex();
            SWPC.UniqueVertBufIdx      = GPUScene.MeshletUniqueVerticesBuffer->GetBindlessIndex();
            SWPC.LocalTriBufIdx        = GPUScene.MeshletLocalTrianglesBuffer->GetBindlessIndex();
            SWPC.SWClusterListIdx      = SWClusterListBuffer->GetBindlessIndex();
            SWPC.SWClusterCountIdx     = SWClusterCountBuffer->GetBindlessIndex();
            SWPC.VisBuffer64Idx        = VisBuffer64->GetBindlessIndex();
            SWPC.ViewportWidth         = W;
            SWPC.ViewportHeight        = H;
            SWPC.EarlyHiZTexIdx        = Ctx.GetTexture(CurrHiZHandle)->GetBindlessIndex();
            SWPC.HiZWidth              = HiZW;
            SWPC.HiZHeight             = HiZH;
            SWPC.bEnableEarlyHiZ       = 1u;
            Cmd.SetComputePipeline(NaniteSWRasterPSO);
            Cmd.SetPushConstants(&SWPC, sizeof(SWPC));
            Cmd.DispatchIndirect(SWDispatchArgsBuffer, 0);

            Cmd.TransitionBuffer(SWDispatchArgsBuffer, ERHIAccess::IndirectArgs, ERHIAccess::UAVCompute);
        });

    }

    // ------------------------------------------------------------------------
    // Pass 4: Build Final Hi-Z Pyramid (reads unified VisBuffer64 directly!)
    // ------------------------------------------------------------------------
    TArray<FRDGTextureUsage> HiZFinalTexReads;
    if (!bUnifiedVisBuffer64) HiZFinalTexReads.push_back({ Out.SceneDepth, ERHIAccess::SRVCompute });
    TArray<FRDGBufferUsage> HiZFinalBufReads;
    if (VisBuffer64H.IsValid()) HiZFinalBufReads.push_back({ VisBuffer64H, ERHIAccess::SRVCompute });
    Builder.AddPass("GPUDriven_BuildHiZ_Final",
        HiZFinalTexReads,
        { { CurrHiZHandle, ERHIAccess::UAVCompute } },
        HiZFinalBufReads,
        {},
        [this, RecordHiZBuild, Out, CurrHiZHandle](FRDGPassExecuteContext& Ctx)
    {
        RecordHiZBuild(Ctx.RHICmdList, bUnifiedVisBuffer64 ? FRHITextureRef{} : Ctx.GetTexture(Out.SceneDepth), Ctx.GetTexture(CurrHiZHandle));
    });
    } // if (bUsePrevHiZ)

    // ------------------------------------------------------------------------
    // Pass 5: 8x8 Tile Substrate Material Binning Compute Visibility Resolve
    // ------------------------------------------------------------------------
    const uint32 TilesX = (W + 7u) / 8u;
    const uint32 TilesY = (H + 7u) / 8u;
    const uint32 TotalTiles = std::max(1u, TilesX * TilesY);
    const bool bCanUseTileBinResolve = VisTileClassifyPSO && BuildVisTileArgsPSO && ResolveSimpleTilePSO && ResolveComplexTilePSO;
    if (bCanUseTileBinResolve && (!SimpleTileListBuffer || TileBinCapacity < TotalTiles))
    {
        TileBinCapacity = std::max(TotalTiles, 1024u);
        SimpleTileListBuffer = GDynamicRHI->CreateBuffer(
            { static_cast<uint64>(TileBinCapacity) * sizeof(uint32), sizeof(uint32), EBufferUsageFlags::StorageBuffer, "GPUDriven_SimpleTileList" });
        ComplexTileListBuffer = GDynamicRHI->CreateBuffer(
            { static_cast<uint64>(TileBinCapacity) * sizeof(uint32), sizeof(uint32), EBufferUsageFlags::StorageBuffer, "GPUDriven_ComplexTileList" });
        SortedSimpleTileListBuffer = GDynamicRHI->CreateBuffer(
            { static_cast<uint64>(TileBinCapacity) * sizeof(uint32), sizeof(uint32), EBufferUsageFlags::StorageBuffer, "GPUDriven_SortedSimpleTileList" });
        SortedComplexTileListBuffer = GDynamicRHI->CreateBuffer(
            { static_cast<uint64>(TileBinCapacity) * sizeof(uint32), sizeof(uint32), EBufferUsageFlags::StorageBuffer, "GPUDriven_SortedComplexTileList" });
        TileBinCountersBuffer = GDynamicRHI->CreateBuffer(
            { sizeof(FVisTileBinCountersGPU), sizeof(FVisTileBinCountersGPU), EBufferUsageFlags::StorageBuffer | EBufferUsageFlags::TransferDst, "GPUDriven_TileBinCounters" });
        TileBinIndirectArgsBuffer = GDynamicRHI->CreateBuffer(
            { 2ull * sizeof(FGPUDrawMeshTasksIndirectCommand), sizeof(FGPUDrawMeshTasksIndirectCommand),
              EBufferUsageFlags::StorageBuffer | EBufferUsageFlags::IndirectBuffer, "GPUDriven_TileBinIndirectArgs" });
    }

    if (bCanUseTileBinResolve && SimpleTileListBuffer && ComplexTileListBuffer && TileBinCountersBuffer && TileBinIndirectArgsBuffer)
    {
        FRDGBufferHandle SimpleTileH  = Builder.RegisterExternalBuffer("GPUDriven_SimpleTileList", SimpleTileListBuffer, ERHIAccess::UAVCompute);
        FRDGBufferHandle ComplexTileH = Builder.RegisterExternalBuffer("GPUDriven_ComplexTileList", ComplexTileListBuffer, ERHIAccess::UAVCompute);
        FRDGBufferHandle SortedSimpleH  = SortedSimpleTileListBuffer  ? Builder.RegisterExternalBuffer("GPUDriven_SortedSimpleTileList",  SortedSimpleTileListBuffer,  ERHIAccess::UAVCompute) : FRDGBufferHandle{};
        FRDGBufferHandle SortedComplexH = SortedComplexTileListBuffer ? Builder.RegisterExternalBuffer("GPUDriven_SortedComplexTileList", SortedComplexTileListBuffer, ERHIAccess::UAVCompute) : FRDGBufferHandle{};
        if (SortedSimpleH.IsValid())  Builder.QueueBufferExtraction(SortedSimpleH,  ERHIAccess::UAVCompute);
        if (SortedComplexH.IsValid()) Builder.QueueBufferExtraction(SortedComplexH, ERHIAccess::UAVCompute);
        FRDGBufferHandle TileCntH     = Builder.RegisterExternalBuffer("GPUDriven_TileBinCounters", TileBinCountersBuffer, ERHIAccess::UAVCompute);
        FRDGBufferHandle TileArgsH    = Builder.RegisterExternalBuffer("GPUDriven_TileBinIndirectArgs", TileBinIndirectArgsBuffer, ERHIAccess::UAVCompute);
        Builder.QueueBufferExtraction(SimpleTileH,  ERHIAccess::UAVCompute);
        Builder.QueueBufferExtraction(ComplexTileH, ERHIAccess::UAVCompute);
        Builder.QueueBufferExtraction(TileCntH,     ERHIAccess::UAVCompute);
        Builder.QueueBufferExtraction(TileArgsH,    ERHIAccess::UAVCompute);

        TArray<FRDGBufferUsage> BinBufReads;
        BinBufReads.push_back({ VisClustersH, ERHIAccess::SRVCompute });
        if (VisBuffer64H.IsValid()) BinBufReads.push_back({ VisBuffer64H, ERHIAccess::SRVCompute });
        if (GPUScene.GetInstanceBufferRDG().IsValid()) BinBufReads.push_back({ GPUScene.GetInstanceBufferRDG(), ERHIAccess::SRVCompute });
        if (GPUScene.GetInstanceOverrideBufferRDG().IsValid()) BinBufReads.push_back({ GPUScene.GetInstanceOverrideBufferRDG(), ERHIAccess::SRVCompute });

        TArray<FRDGTextureUsage> ResTexReads;
        if (!bUnifiedVisBuffer64 && VisBuffer.IsValid()) ResTexReads.push_back({ VisBuffer, ERHIAccess::SRVCompute });
        Builder.AddPass("GPUDriven_VisibilityResolve",
            ResTexReads,
            { { Out.GBufferA, ERHIAccess::UAVCompute }, { Out.GBufferB, ERHIAccess::UAVCompute },
              { Out.GBufferC, ERHIAccess::UAVCompute }, { Out.MotionVector, ERHIAccess::UAVCompute } },
            BinBufReads,
            [&]() {
                TArray<FRDGBufferUsage> W = {
                    { SimpleTileH, ERHIAccess::UAVCompute }, { ComplexTileH, ERHIAccess::UAVCompute },
                    { TileCntH, ERHIAccess::UAVCompute },    { TileArgsH, ERHIAccess::UAVCompute }
                };
                if (SortedSimpleH.IsValid())  W.push_back({ SortedSimpleH,  ERHIAccess::UAVCompute });
                if (SortedComplexH.IsValid()) W.push_back({ SortedComplexH, ERHIAccess::UAVCompute });
                return W;
            }(),
            [this, VisBuffer, Out, &GPUScene, ActiveCamBuf, View, W, H, TilesX, TilesY, ActiveVis64Idx](FRDGPassExecuteContext& Ctx)
        {
            auto& Cmd = Ctx.RHICmdList;
            Cmd.FillBuffer(TileBinCountersBuffer, 0, sizeof(FVisTileBinCountersGPU), 0u);
            Cmd.RHIMemoryBarrier(ERHIAccess::CopyDst, ERHIAccess::UAVCompute);

            FVisTileResolvePC TPC{};
            TPC.CameraBufferIdx          = ActiveCamBuf->GetBindlessIndex();
            TPC.VisBufferSrvIdx          = bUnifiedVisBuffer64 ? 0xFFFFFFFFu : Ctx.GetTexture(VisBuffer)->GetBindlessIndex();
            TPC.InstanceBufferIdx        = GPUScene.InstanceBuffer->GetBindlessIndex();
            TPC.MeshletBufferIdx         = GPUScene.MeshletBuffer->GetBindlessIndex();
            TPC.MeshletInstanceBufferIdx = VisibleClustersBuffer->GetBindlessIndex();
            TPC.VertexPoolIdx            = GPUScene.VertexPoolBuffer->GetBindlessIndex();
            TPC.IndexPoolIdx             = GPUScene.IndexPoolBuffer->GetBindlessIndex();
            TPC.MaterialBufferIdx        = GPUScene.MaterialBuffer->GetBindlessIndex();
            TPC.LinearSamplerIdx         = GetMaterialLinearSampler(View.MipLodBias)->GetBindlessIndex();
            TPC.ViewportWidth            = W;
            TPC.ViewportHeight           = H;
            TPC.OverrideBufferIdx        = (GPUScene.HasActiveDitherOverrides() && GPUScene.GetActiveInstanceOverrideBuffer())
                                           ? GPUScene.GetActiveInstanceOverrideBuffer()->GetBindlessIndex()
                                           : 0xFFFFFFFFu;
            TPC.VisBuffer64Idx           = ActiveVis64Idx;
            TPC.SimpleTileListBufIdx     = SimpleTileListBuffer->GetBindlessIndex();
            TPC.ComplexTileListBufIdx    = ComplexTileListBuffer->GetBindlessIndex();
            TPC.TileCountersBufIdx       = TileBinCountersBuffer->GetBindlessIndex();
            TPC.TileIndirectArgsBufIdx   = TileBinIndirectArgsBuffer->GetBindlessIndex();
            TPC.GBufferAUavIdx           = Ctx.GetTexture(Out.GBufferA)->GetBindlessUAVIndex();
            TPC.GBufferBUavIdx           = Ctx.GetTexture(Out.GBufferB)->GetBindlessUAVIndex();
            TPC.GBufferCUavIdx           = Ctx.GetTexture(Out.GBufferC)->GetBindlessUAVIndex();
            TPC.MotionVecUavIdx          = Ctx.GetTexture(Out.MotionVector)->GetBindlessUAVIndex();
            TPC.SortedSimpleTileBufIdx   = (VisTileRadixSortPSO && SortedSimpleTileListBuffer)  ? SortedSimpleTileListBuffer->GetBindlessIndex()  : 0xFFFFFFFFu;
            TPC.SortedComplexTileBufIdx  = (VisTileRadixSortPSO && SortedComplexTileListBuffer) ? SortedComplexTileListBuffer->GetBindlessIndex() : 0xFFFFFFFFu;

            // 1. 8x8 Tile Substrate 3-bit Topology Classification (+ instant sky fast-clear)
            Cmd.SetComputePipeline(VisTileClassifyPSO);
            Cmd.SetPushConstants(&TPC, sizeof(TPC));
            Cmd.Dispatch(TilesX, TilesY, 1u);
            Cmd.RHIMemoryBarrier(ERHIAccess::UAVCompute, ERHIAccess::UAVCompute);

            // 1b. 8-bit Material Radix Sort over Simple & Complex Tile Lists (clusters Bindless texture pages!)
            if (VisTileRadixSortPSO && SortedSimpleTileListBuffer && SortedComplexTileListBuffer)
            {
                Cmd.SetComputePipeline(VisTileRadixSortPSO);
                Cmd.SetPushConstants(&TPC, sizeof(TPC));
                Cmd.Dispatch(1u, 1u, 1u);
            }

            // 2. Build Indirect Dispatch Arguments for Simple vs Complex Substrate Tile Bins
            Cmd.SetComputePipeline(BuildVisTileArgsPSO);
            Cmd.SetPushConstants(&TPC, sizeof(TPC));
            Cmd.Dispatch(1u, 1u, 1u);
            Cmd.TransitionBuffer(TileBinIndirectArgsBuffer, ERHIAccess::UAVCompute, ERHIAccess::IndirectArgs);
            Cmd.RHIMemoryBarrier(ERHIAccess::UAVCompute, ERHIAccess::UAVCompute);

            // 3a. Fast-path Low-VGPR Single-Slab Standard PBR Tiles
            Cmd.SetComputePipeline(ResolveSimpleTilePSO);
            Cmd.SetPushConstants(&TPC, sizeof(TPC));
            Cmd.DispatchIndirect(TileBinIndirectArgsBuffer, 0);

            // 3b. Full Multi-Slab ClearCoat/Substrate + Instance Override Tiles
            Cmd.SetComputePipeline(ResolveComplexTilePSO);
            Cmd.SetPushConstants(&TPC, sizeof(TPC));
            Cmd.DispatchIndirect(TileBinIndirectArgsBuffer, sizeof(FGPUDrawMeshTasksIndirectCommand));

            Cmd.TransitionBuffer(TileBinIndirectArgsBuffer, ERHIAccess::IndirectArgs, ERHIAccess::UAVCompute);
        });

        if (ActiveVis64Idx != 0xFFFFFFFFu && SWDepthCommitPSO && VisBuffer64H.IsValid())
        {
            Builder.AddPass("GPUDriven_CommitSWDepth",
                {},
                { { Out.SceneDepth, ERHIAccess::DSVWrite } },
                { { VisBuffer64H, ERHIAccess::SRVGraphics } },
                {},
                [this, Out, View, W, H, ActiveVis64Idx](FRDGPassExecuteContext& Ctx)
            {
                auto& Cmd = Ctx.RHICmdList;
                FRHIRenderingInfo Info;
                Info.RenderArea = View.ViewportSize;
                Info.DepthAttachment = { Ctx.GetTexture(Out.SceneDepth), ELoadOp::Load, EStoreOp::Store, 0.0f };
                Cmd.BeginRendering(Info);
                Cmd.SetViewport(0, 0, static_cast<float>(W), static_cast<float>(H));
                Cmd.SetScissor(0, 0, W, H);
                Cmd.SetGraphicsPipeline(SWDepthCommitPSO);
                FResolvePC RPC{};
                RPC.ViewportWidth  = W;
                RPC.ViewportHeight = H;
                RPC.VisBuffer64Idx = ActiveVis64Idx;
                Cmd.SetPushConstants(&RPC, sizeof(RPC));
                Cmd.Draw(3, 1, 0, 0);
                Cmd.EndRendering();
            });
        }
    }
    else
    {
    TArray<FRDGBufferUsage> ResolveBufReads;
    ResolveBufReads.push_back({ VisClustersH, ERHIAccess::SRVGraphics });
    if (VisBuffer64H.IsValid()) ResolveBufReads.push_back({ VisBuffer64H, ERHIAccess::SRVGraphics });
    if (GPUScene.GetInstanceBufferRDG().IsValid())
    {
        ResolveBufReads.push_back({ GPUScene.GetInstanceBufferRDG(), ERHIAccess::SRVGraphics });
    }
    if (GPUScene.GetInstanceOverrideBufferRDG().IsValid())
    {
        ResolveBufReads.push_back({ GPUScene.GetInstanceOverrideBufferRDG(), ERHIAccess::SRVGraphics });
    }
    TArray<FRDGTextureUsage> ResGfxTexReads;
    if (!bUnifiedVisBuffer64 && VisBuffer.IsValid()) ResGfxTexReads.push_back({ VisBuffer, ERHIAccess::SRVGraphics });
    Builder.AddPass("GPUDriven_VisibilityResolve",
        ResGfxTexReads,
        { { Out.GBufferA, ERHIAccess::RTV }, { Out.GBufferB, ERHIAccess::RTV },
          { Out.GBufferC, ERHIAccess::RTV }, { Out.MotionVector, ERHIAccess::RTV },
          { Out.SceneDepth, ERHIAccess::DSVWrite } },
        ResolveBufReads,
        {},
        [this, VisBuffer, Out, &GPUScene, ActiveCamBuf, View, W, H, ActiveVis64Idx](FRDGPassExecuteContext& Ctx)
    {
        auto& Cmd = Ctx.RHICmdList;

        FRHIRenderingInfo Info;
        Info.RenderArea = View.ViewportSize;
        Info.ColorAttachments = {
            { Ctx.GetTexture(Out.GBufferA),     ELoadOp::DontCare, EStoreOp::Store, FLinearColor(0, 0, 0, 0) },
            { Ctx.GetTexture(Out.GBufferB),     ELoadOp::DontCare, EStoreOp::Store, FLinearColor(0.5f, 0.5f, 0.5f, 0.5f) },
            { Ctx.GetTexture(Out.GBufferC),     ELoadOp::DontCare, EStoreOp::Store, FLinearColor(0, 0, 0, 1) },
            { Ctx.GetTexture(Out.MotionVector), ELoadOp::DontCare, EStoreOp::Store, FLinearColor(0, 0, 0, 0) }
        };
        Info.DepthAttachment = { Ctx.GetTexture(Out.SceneDepth), ELoadOp::Load, EStoreOp::Store, 0.0f };

        Cmd.BeginRendering(Info);
        Cmd.SetViewport(0, 0, static_cast<float>(W), static_cast<float>(H));
        Cmd.SetScissor(0, 0, W, H);
        Cmd.SetGraphicsPipeline(VisResolvePSO);

        FResolvePC RPC{};
        RPC.CameraBufferIdx          = ActiveCamBuf->GetBindlessIndex();
        RPC.VisBufferUavIdx          = bUnifiedVisBuffer64 ? 0xFFFFFFFFu : Ctx.GetTexture(VisBuffer)->GetBindlessIndex();
        RPC.InstanceBufferIdx        = GPUScene.InstanceBuffer->GetBindlessIndex();
        RPC.MeshletBufferIdx         = GPUScene.MeshletBuffer->GetBindlessIndex();
        RPC.MeshletInstanceBufferIdx = VisibleClustersBuffer->GetBindlessIndex();
        RPC.VertexPoolIdx            = GPUScene.VertexPoolBuffer->GetBindlessIndex();
        RPC.IndexPoolIdx             = GPUScene.IndexPoolBuffer->GetBindlessIndex();
        RPC.MaterialBufferIdx        = GPUScene.MaterialBuffer->GetBindlessIndex();
        RPC.LinearSamplerIdx         = GetMaterialLinearSampler(View.MipLodBias)->GetBindlessIndex();
        RPC.ViewportWidth            = W;
        RPC.ViewportHeight           = H;
        RPC.OverrideBufferIdx        = GPUScene.GetActiveInstanceOverrideBuffer()
                                       ? GPUScene.GetActiveInstanceOverrideBuffer()->GetBindlessIndex()
                                       : 0xFFFFFFFFu;
        RPC.VisBuffer64Idx           = ActiveVis64Idx;
        Cmd.SetPushConstants(&RPC, sizeof(RPC));

        Cmd.Draw(3, 1, 0, 0);
        Cmd.EndRendering();
    });
    } // end fallback graphics VisResolve

    if (GPUScene.HasVirtualClusterPages() && GPUScene.ResolvePageFaultsPSO)
    {
        FRDGBufferHandle PageTblH = Builder.RegisterExternalBuffer("Nanite_ClusterPageTable", GPUScene.ClusterPageTableBuffer, ERHIAccess::UAVCompute);
        FRDGBufferHandle FaultQH  = Builder.RegisterExternalBuffer("Nanite_PageFaultQueue",   GPUScene.PageFaultQueueBuffer,   ERHIAccess::UAVCompute);
        FRDGBufferHandle FaultCntH= Builder.RegisterExternalBuffer("Nanite_PageFaultCount",   GPUScene.PageFaultCountBuffer,   ERHIAccess::UAVCompute);
        Builder.QueueBufferExtraction(PageTblH,  ERHIAccess::UAVCompute);
        Builder.QueueBufferExtraction(FaultQH,   ERHIAccess::UAVCompute);
        Builder.QueueBufferExtraction(FaultCntH, ERHIAccess::UAVCompute);

        Builder.AddPass("GPUDriven_NanitePageStreamingResolve",
            {}, {},
            { { FaultQH, ERHIAccess::SRVCompute }, { FaultCntH, ERHIAccess::SRVCompute } },
            { { PageTblH, ERHIAccess::UAVCompute } },
            [&GPUScene, FrameIndex](FRDGPassExecuteContext& Ctx)
        {
            struct FNanitePageStreamPC
            {
                uint32 PageTableBufIdx;
                uint32 PageFaultQueueBufIdx;
                uint32 PageFaultCountBufIdx;
                uint32 MaxFaultRequests;
                uint32 VirtualPageCount;
                uint32 FrameIndex;
                uint32 AutoPromoteBudget;
                uint32 Pad0;
            } SPC{};
            SPC.PageTableBufIdx      = GPUScene.ClusterPageTableBuffer->GetBindlessIndex();
            SPC.PageFaultQueueBufIdx = GPUScene.PageFaultQueueBuffer->GetBindlessIndex();
            SPC.PageFaultCountBufIdx = GPUScene.PageFaultCountBuffer->GetBindlessIndex();
            SPC.MaxFaultRequests     = FGPUScene::kMaxNanitePageFaultRequests;
            SPC.VirtualPageCount     = GPUScene.GetVirtualPageCount();
            SPC.FrameIndex           = static_cast<uint32>(FrameIndex);
            SPC.AutoPromoteBudget    = 16u; // Stream up to 16 x 128 KB (2 MB/frame) virtual cluster pages smoothly
            auto& Cmd = Ctx.RHICmdList;
            Cmd.SetComputePipeline(GPUScene.ResolvePageFaultsPSO);
            Cmd.SetPushConstants(&SPC, sizeof(SPC));
            Cmd.Dispatch((FGPUScene::kMaxNanitePageFaultRequests + 63u) / 64u, 1u, 1u);
        });
    }

    if (OutDebugOutputs && VisDebugExportPSO)
    {
        const ETextureUsageFlags DbgFlags = ETextureUsageFlags::Storage | ETextureUsageFlags::Sampled;
        OutDebugOutputs->VisibilityBuffer = Builder.CreateTexture("VisibilityBuffer_Merged",  { W, H, 1, 1, EPixelFormat::R32_UINT, DbgFlags });
        OutDebugOutputs->ClusterID        = Builder.CreateTexture("Visibility_ClusterID",     { W, H, 1, 1, EPixelFormat::R32_UINT, DbgFlags });
        OutDebugOutputs->MaterialDepth    = Builder.CreateTexture("Visibility_MaterialDepth", { W, H, 1, 1, EPixelFormat::R32_UINT, DbgFlags });

        TArray<FRDGBufferUsage> DbgBufReads;
        DbgBufReads.push_back({ VisClustersH, ERHIAccess::SRVCompute });
        if (VisBuffer64H.IsValid()) DbgBufReads.push_back({ VisBuffer64H, ERHIAccess::SRVCompute });
        if (GPUScene.GetInstanceBufferRDG().IsValid()) DbgBufReads.push_back({ GPUScene.GetInstanceBufferRDG(), ERHIAccess::SRVCompute });

        TArray<FRDGTextureUsage> DbgTexReads;
        if (!bUnifiedVisBuffer64 && VisBuffer.IsValid()) DbgTexReads.push_back({ VisBuffer, ERHIAccess::SRVCompute });
        const FVisibilityDebugOutputs DbgTargets = *OutDebugOutputs;
        Builder.AddPass("GPUDriven_VisibilityDebugExport",
            DbgTexReads,
            {
                { DbgTargets.VisibilityBuffer, ERHIAccess::UAVCompute },
                { DbgTargets.ClusterID,        ERHIAccess::UAVCompute },
                { DbgTargets.MaterialDepth,    ERHIAccess::UAVCompute }
            },
            DbgBufReads,
            {},
            [this, VisBuffer, DbgTargets, &GPUScene, ActiveCamBuf, W, H, ActiveVis64Idx](FRDGPassExecuteContext& Ctx)
        {
            struct FVisDebugExportPC
            {
                uint32 CameraBufferIdx;
                uint32 VisBufferSrvIdx;
                uint32 VisBuffer64Idx;
                uint32 InstanceBufferIdx;
                uint32 MeshletBufferIdx;
                uint32 MeshletInstanceBufferIdx;
                uint32 VertexPoolIdx;
                uint32 IndexPoolIdx;
                uint32 ViewportWidth;
                uint32 ViewportHeight;
                uint32 OutVisBufUavIdx;
                uint32 OutClusterIDUavIdx;
                uint32 OutMatDepthUavIdx;
                uint32 Pad0;
                uint32 Pad1;
                uint32 Pad2;
            } DPC{};
            static_assert(sizeof(FVisDebugExportPC) == 64, "FVisDebugExportPC must be 64 bytes");
            DPC.CameraBufferIdx          = ActiveCamBuf->GetBindlessIndex();
            DPC.VisBufferSrvIdx          = bUnifiedVisBuffer64 ? 0xFFFFFFFFu : Ctx.GetTexture(VisBuffer)->GetBindlessIndex();
            DPC.VisBuffer64Idx           = ActiveVis64Idx;
            DPC.InstanceBufferIdx        = GPUScene.InstanceBuffer->GetBindlessIndex();
            DPC.MeshletBufferIdx         = GPUScene.MeshletBuffer->GetBindlessIndex();
            DPC.MeshletInstanceBufferIdx = VisibleClustersBuffer->GetBindlessIndex();
            DPC.VertexPoolIdx            = GPUScene.VertexPoolBuffer->GetBindlessIndex();
            DPC.IndexPoolIdx             = GPUScene.IndexPoolBuffer->GetBindlessIndex();
            DPC.ViewportWidth            = W;
            DPC.ViewportHeight           = H;
            DPC.OutVisBufUavIdx          = Ctx.GetTexture(DbgTargets.VisibilityBuffer)->GetBindlessUAVIndex();
            DPC.OutClusterIDUavIdx       = Ctx.GetTexture(DbgTargets.ClusterID)->GetBindlessUAVIndex();
            DPC.OutMatDepthUavIdx        = Ctx.GetTexture(DbgTargets.MaterialDepth)->GetBindlessUAVIndex();

            auto& Cmd = Ctx.RHICmdList;
            Cmd.SetComputePipeline(VisDebugExportPSO);
            Cmd.SetPushConstants(&DPC, sizeof(DPC));
            Cmd.Dispatch((W + 7u) / 8u, (H + 7u) / 8u, 1u);
        });
    }

    // Advance Hi-Z ping-pong state for next frame
    HiZReadIdx = WriteIdx;
    bHasPrevHiZ = true;

    return Out;
}

void FGPUDrivenVisibilityPass::RebuildHiZAfterDynamicDepth(
    FRDGBuilder& Builder,
    FRDGTextureHandle SceneDepth,
    FRDGTextureHandle HiZHandle,
    const FIntPoint& ViewportSize)
{
    if (!SceneDepth.IsValid() || !HiZHandle.IsValid() || !HiZMip0PSO || !HiZDownsamplePSO ||
        HiZWidth == 0 || HiZHeight == 0 || HiZMipCount == 0)
    {
        return;
    }

    const uint32 W = static_cast<uint32>(std::max(1, ViewportSize.X));
    const uint32 H = static_cast<uint32>(std::max(1, ViewportSize.Y));
    const uint32 HiZW = HiZWidth;
    const uint32 HiZH = HiZHeight;
    const uint32 MipCount = HiZMipCount;

    Builder.AddPass("GPUDriven_RebuildHiZ_PostDynamic",
        { { SceneDepth, ERHIAccess::SRVCompute } },
        { { HiZHandle, ERHIAccess::UAVCompute } },
        [this, SceneDepth, HiZHandle, W, H, HiZW, HiZH, MipCount](FRDGPassExecuteContext& Ctx)
    {
        auto& Cmd = Ctx.RHICmdList;
        auto DepthTex = Ctx.GetTexture(SceneDepth);
        auto HiZTex   = Ctx.GetTexture(HiZHandle);
        if (!DepthTex || !HiZTex) return;

        Cmd.SetComputePipeline(HiZMip0PSO);
        FHiZPushConstants PC0{ DepthTex->GetBindlessIndex(), HiZTex->GetMipBindlessUAVIndex(0), W, H, HiZW, HiZH, 0xFFFFFFFFu, 0u };
        Cmd.SetPushConstants(&PC0, sizeof(PC0));
        Cmd.Dispatch((HiZW + 7u) / 8u, (HiZH + 7u) / 8u, 1u);

        if (MipCount > 1)
        {
            uint32 PrevW = HiZW;
            uint32 PrevH = HiZH;
            uint32 Mip = 1u;
            while (Mip < MipCount)
            {
                Cmd.RHIMemoryBarrier(ERHIAccess::UAVCompute, ERHIAccess::UAVCompute);
                if (HiZSpdTailPSO && PrevW <= 64u && PrevH <= 64u)
                {
                    const uint32 NumBatch = std::min(4u, MipCount - Mip);
                    const uint32 U0 = HiZTex->GetMipBindlessUAVIndex(Mip);
                    const uint32 U1 = (NumBatch > 1u) ? HiZTex->GetMipBindlessUAVIndex(Mip + 1u) : U0;
                    const uint32 U2 = (NumBatch > 2u) ? HiZTex->GetMipBindlessUAVIndex(Mip + 2u) : U0;
                    const uint32 U3 = (NumBatch > 3u) ? HiZTex->GetMipBindlessUAVIndex(Mip + 3u) : U0;
                    FHiZPushConstants PCT{
                        HiZTex->GetMipBindlessUAVIndex(Mip - 1u),
                        (U0 & 0xFFFFu) | ((U1 & 0xFFFFu) << 16u),
                        PrevW,
                        PrevH,
                        (U2 & 0xFFFFu) | ((U3 & 0xFFFFu) << 16u),
                        NumBatch,
                        0xFFFFFFFFu,
                        0u
                    };
                    Cmd.SetComputePipeline(HiZSpdTailPSO);
                    Cmd.SetPushConstants(&PCT, sizeof(PCT));
                    Cmd.Dispatch(1u, 1u, 1u);
                    for (uint32 k = 0u; k < NumBatch; ++k)
                    {
                        PrevW = std::max(1u, PrevW / 2u);
                        PrevH = std::max(1u, PrevH / 2u);
                    }
                    Mip += NumBatch;
                }
                else
                {
                    const uint32 DstW = std::max(1u, PrevW / 2u);
                    const uint32 DstH = std::max(1u, PrevH / 2u);
                    FHiZPushConstants PCM{ HiZTex->GetMipBindlessUAVIndex(Mip - 1u), HiZTex->GetMipBindlessUAVIndex(Mip), PrevW, PrevH, DstW, DstH, 0xFFFFFFFFu, 0u };
                    Cmd.SetComputePipeline(HiZDownsamplePSO);
                    Cmd.SetPushConstants(&PCM, sizeof(PCM));
                    Cmd.Dispatch((DstW + 7u) / 8u, (DstH + 7u) / 8u, 1u);
                    PrevW = DstW;
                    PrevH = DstH;
                    ++Mip;
                }
            }
        }
    });
}
