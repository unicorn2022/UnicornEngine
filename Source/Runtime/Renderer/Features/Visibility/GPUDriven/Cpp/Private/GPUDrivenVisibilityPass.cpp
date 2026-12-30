#include "GPUDrivenVisibilityPass.h"
#include "DynamicRHI.h"
#include "ShaderCompiler.h"

namespace
{
    struct FCullPushConstants
    {
        uint32 CameraBufferIdx;
        uint32 bUsePrevVPForHiZ;
        uint32 bEnableConeCull;
        uint32 InstanceBufferIdx;
        uint32 MeshletBufferIdx;
        uint32 MeshletInstanceBufferIdx;
        uint32 DrawArgsIdx;
        uint32 DrawCountIdx;
        uint32 OccludedListIdx;
        uint32 OccludedCountIdx;
        uint32 HiZTexIdx;
        uint32 SamplerIdx;
        uint32 MeshletInstanceCount;
        uint32 PackHiZWH;
        uint32 PackHiZMipUse;
        uint32 CullBlockSumsIdx;
    };
    static_assert(sizeof(FCullPushConstants) == 64, "FCullPushConstants must be 64 bytes");

    struct FHiZPushConstants
    {
        uint32 SrcIdx;
        uint32 DstUavIdx;
        uint32 SrcWidth;
        uint32 SrcHeight;
        uint32 DstWidth;
        uint32 DstHeight;
    };

    struct FVisRasterPC
    {
        float ViewProj[16];
        uint32 InstanceBufferIdx;
        uint32 MeshletBufferIdx;
        uint32 MeshletInstanceBufferIdx;
        uint32 MaterialBufferIdx;
        uint32 LinearSamplerIdx;
        uint32 OverrideBufferIdx;
    };
    static_assert(sizeof(FVisRasterPC) == 88, "FVisRasterPC must be 88 bytes");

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
    };
    static_assert(sizeof(FResolvePC) == 48, "FResolvePC must be 48 bytes");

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
    };
    static_assert(sizeof(FMeshVisPC) == 108, "FMeshVisPC must be 108 bytes");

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
        uint32 MeshTaskArgsIdx;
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
    };
    static_assert(sizeof(FCameraMatricesGPU) == 336, "FCameraMatricesGPU must be 336 bytes");
}

bool FGPUDrivenVisibilityPass::GForceDisableMeshShader = false;

FGPUDrivenVisibilityPass::FGPUDrivenVisibilityPass()
{
    Desc.TypeName = "GPUDrivenVisibilityPass";
    Desc.StageId = "Visibility";
    Desc.DisplayName = LOCTEXT("Pass_GPUDrivenVis", "可见性阶段: GPU 驱动 (Hi-Z)");
    Desc.Category = LOCTEXT("Cat_Visibility", "可见性");
    Desc.BriefDescription = LOCTEXT("Pass_GPUDrivenVis_Brief",
        "基于 FGPUScene 的两遍 Hi-Z 遮挡剔除与间接绘制，仅输出紧凑 VisibilityBuffer，随后通过解析重心坐标与导数 Resolve 生成标准 G-Buffer。");
    Desc.Inputs = {
        { "GPUScene", LOCTEXT("Pin_GPUScene", "GPU 场景缓冲"), LOCTEXT("Pin_GPUScene_D", "全局实例/几何/材质 SSBO"), EPassPinDirection::Input, EPassResourceKind::Buffer }
    };
    Desc.Outputs = {
        { "GBufferA",     LOCTEXT("Pin_GBA", "基础色/金属度 (GBufferA)"), LOCTEXT("Pin_GBA_D", "RGB=基础色, A=金属度"), EPassPinDirection::Output, EPassResourceKind::Texture2D, EPixelFormat::R8G8B8A8_UNORM },
        { "GBufferB",     LOCTEXT("Pin_GBB", "法线/粗糙度 (GBufferB)"),   LOCTEXT("Pin_GBB_D", "RG=八面体法线, B=粗糙度, A=高光"), EPassPinDirection::Output, EPassResourceKind::Texture2D, EPixelFormat::R16G16B16A16_UNORM },
        { "GBufferC",     LOCTEXT("Pin_GBC", "自发光/AO (GBufferC)"),   LOCTEXT("Pin_GBC_D", "RGB=HDR 自发光, A=AO"), EPassPinDirection::Output, EPassResourceKind::Texture2D, EPixelFormat::R16G16B16A16_SFLOAT },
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
    // GBuffer(24B/px) + VisibilityBuffer R32_UINT(4B/px) = 28 B/pixel
    FP.GpuTransientEstBytes = Pixels * 28;
    return FP;
}

bool FGPUDrivenVisibilityPass::Initialize(FDynamicRHI& RHI)
{
    NearestClampSampler = RHI.CreateSampler({ ESamplerFilter::Nearest, ESamplerAddressMode::ClampToEdge, 1.0f });
    LinearRepeatSampler = RHI.CreateSampler({ ESamplerFilter::Linear, ESamplerAddressMode::Repeat, 8.0f });

    auto& SCM = FShaderCompilerManager::Get();

    const auto Cull1Out = SCM.CompileShader({ "/Features/Visibility/GPUDriven/InstanceCull.usf", "Phase1CullCS", EShaderFrequency::Compute });
    const auto Cull2Out = SCM.CompileShader({ "/Features/Visibility/GPUDriven/InstanceCull.usf", "Phase2CullCS", EShaderFrequency::Compute });
    const auto BlockScanOut  = SCM.CompileShader({ "/Features/Visibility/GPUDriven/InstanceCull.usf", "CullBlockScanCS",  EShaderFrequency::Compute });
    const auto GlobalScanOut = SCM.CompileShader({ "/Features/Visibility/GPUDriven/InstanceCull.usf", "CullGlobalScanCS", EShaderFrequency::Compute });
    const auto ScatterOut    = SCM.CompileShader({ "/Features/Visibility/GPUDriven/InstanceCull.usf", "CullScatterCS",    EShaderFrequency::Compute });
    const auto HiZ0Out  = SCM.CompileShader({ "/Features/Visibility/GPUDriven/HiZBuild.usf", "HiZMip0CS", EShaderFrequency::Compute });
    const auto HiZDOut  = SCM.CompileShader({ "/Features/Visibility/GPUDriven/HiZBuild.usf", "HiZDownsampleCS", EShaderFrequency::Compute });
    const auto RastVSOut = SCM.CompileShader({ "/Features/Visibility/GPUDriven/VisibilityRaster.usf", "MainVS", EShaderFrequency::Vertex });
    const auto RastPSOut = SCM.CompileShader({ "/Features/Visibility/GPUDriven/VisibilityRaster.usf", "MainPS", EShaderFrequency::Pixel });
    const auto ResVSOut  = SCM.CompileShader({ "/Features/Visibility/GPUDriven/VisibilityResolve.usf", "MainVS", EShaderFrequency::Vertex });
    const auto ResPSOut  = SCM.CompileShader({ "/Features/Visibility/GPUDriven/VisibilityResolve.usf", "MainPS", EShaderFrequency::Pixel });

    if (!Cull1Out.bSuccess || !Cull2Out.bSuccess || !BlockScanOut.bSuccess || !GlobalScanOut.bSuccess || !ScatterOut.bSuccess ||
        !HiZ0Out.bSuccess || !HiZDOut.bSuccess ||
        !RastVSOut.bSuccess || !RastPSOut.bSuccess || !ResVSOut.bSuccess || !ResPSOut.bSuccess)
    {
        return false;
    }

    Phase1CullPSO     = RHI.CreateComputePipelineState(RHI.CreateShader(EShaderFrequency::Compute, Cull1Out.SpirvBytes,      "Phase1CullCS",     "GPUDriven_Phase1CullCS"),     "GPUDriven_Phase1CullPSO");
    Phase2CullPSO     = RHI.CreateComputePipelineState(RHI.CreateShader(EShaderFrequency::Compute, Cull2Out.SpirvBytes,      "Phase2CullCS",     "GPUDriven_Phase2CullCS"),     "GPUDriven_Phase2CullPSO");
    CullBlockScanPSO  = RHI.CreateComputePipelineState(RHI.CreateShader(EShaderFrequency::Compute, BlockScanOut.SpirvBytes,  "CullBlockScanCS",  "GPUDriven_CullBlockScanCS"),  "GPUDriven_CullBlockScanPSO");
    CullGlobalScanPSO = RHI.CreateComputePipelineState(RHI.CreateShader(EShaderFrequency::Compute, GlobalScanOut.SpirvBytes, "CullGlobalScanCS", "GPUDriven_CullGlobalScanCS"), "GPUDriven_CullGlobalScanPSO");
    CullScatterPSO    = RHI.CreateComputePipelineState(RHI.CreateShader(EShaderFrequency::Compute, ScatterOut.SpirvBytes,    "CullScatterCS",    "GPUDriven_CullScatterCS"),    "GPUDriven_CullScatterPSO");
    HiZMip0PSO       = RHI.CreateComputePipelineState(RHI.CreateShader(EShaderFrequency::Compute, HiZ0Out.SpirvBytes,  "HiZMip0CS",    "GPUDriven_HiZMip0CS"),    "GPUDriven_HiZMip0PSO");
    HiZDownsamplePSO = RHI.CreateComputePipelineState(RHI.CreateShader(EShaderFrequency::Compute, HiZDOut.SpirvBytes,  "HiZDownsampleCS", "GPUDriven_HiZDownCS"), "GPUDriven_HiZDownPSO");

    {
        auto VS = RHI.CreateShader(EShaderFrequency::Vertex, RastVSOut.SpirvBytes, "MainVS", "GPUDriven_VisRaster_VS");
        auto PS = RHI.CreateShader(EShaderFrequency::Pixel,  RastPSOut.SpirvBytes, "MainPS", "GPUDriven_VisRaster_PS");

        FRHIGraphicsPipelineDesc PDesc;
        PDesc.VertexShader = VS;
        PDesc.PixelShader = PS;
        PDesc.VertexLayout.Stride = sizeof(FStaticMeshVertex);
        PDesc.VertexLayout.Elements = {
            { 0, offsetof(FStaticMeshVertex, Position), EVertexElementType::Float3 },
            { 3, offsetof(FStaticMeshVertex, UV),       EVertexElementType::Float2 }
        };
        PDesc.ColorAttachmentFormats = { EPixelFormat::R32_UINT };
        PDesc.DepthAttachmentFormat = EPixelFormat::D32_SFLOAT;
        PDesc.CullMode = ECullMode::None;
        PDesc.bDepthTestEnable = true;
        PDesc.bDepthWriteEnable = true;
        PDesc.DepthCompareOp = ECompareOp::Greater;
        PDesc.DebugName = "GPUDriven_VisRasterPSO";
        VisRasterPSO = RHI.CreateGraphicsPipelineState(PDesc);
    }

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
        PDesc.DepthAttachmentFormat = EPixelFormat::Unknown;
        PDesc.CullMode = ECullMode::None;
        PDesc.bDepthTestEnable = false;
        PDesc.bDepthWriteEnable = false;
        PDesc.DebugName = "GPUDriven_VisResolvePSO";
        VisResolvePSO = RHI.CreateGraphicsPipelineState(PDesc);
    }

    const uint32 ZeroCull[4]{};
    for (uint32 i = 0; i < GMaxFramesInFlight; ++i)
    {
        CameraMatrixBuffers[i] = RHI.CreateBuffer(
            { sizeof(FCameraMatricesGPU), sizeof(FCameraMatricesGPU),
              EBufferUsageFlags::StorageBuffer | EBufferUsageFlags::CpuVisible,
              FString("GPUDriven_CameraMatrices_") + std::to_string(i) });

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

    // M21-4: Compile MeshTaskArgs + Compute Triangle Compaction fallback
    const auto BuildTaskArgsOut = SCM.CompileShader({ "/Features/Visibility/GPUDriven/TriangleCompact.usf", "BuildMeshTaskArgsCS", EShaderFrequency::Compute });
    const auto CompactTrisOut   = SCM.CompileShader({ "/Features/Visibility/GPUDriven/TriangleCompact.usf", "CompactTrianglesCS", EShaderFrequency::Compute });
    FShaderCompileRequest CompactVSReq{ "/Features/Visibility/GPUDriven/TriangleCompact.usf", "CompactVisRasterVS", EShaderFrequency::Vertex };
    CompactVSReq.Defines.push_back({ "UNICORN_READONLY_BINDLESS_BUFFERS", "1" });
    FShaderCompileRequest CompactPSReq{ "/Features/Visibility/GPUDriven/TriangleCompact.usf", "CompactVisRasterPS", EShaderFrequency::Pixel };
    CompactPSReq.Defines.push_back({ "UNICORN_READONLY_BINDLESS_BUFFERS", "1" });
    const auto CompactVSOut     = SCM.CompileShader(CompactVSReq);
    const auto CompactPSOut     = SCM.CompileShader(CompactPSReq);
    if (BuildTaskArgsOut.bSuccess && CompactTrisOut.bSuccess && CompactVSOut.bSuccess && CompactPSOut.bSuccess)
    {
        BuildMeshTaskArgsPSO = RHI.CreateComputePipelineState(RHI.CreateShader(EShaderFrequency::Compute, BuildTaskArgsOut.SpirvBytes, "BuildMeshTaskArgsCS", "GPUDriven_BuildMeshTaskArgsCS"), "GPUDriven_BuildMeshTaskArgsPSO");
        CompactTrianglesPSO  = RHI.CreateComputePipelineState(RHI.CreateShader(EShaderFrequency::Compute, CompactTrisOut.SpirvBytes,   "CompactTrianglesCS",  "GPUDriven_CompactTrisCS"),       "GPUDriven_CompactTrisPSO");

        FRHIGraphicsPipelineDesc CDesc;
        CDesc.VertexShader = RHI.CreateShader(EShaderFrequency::Vertex, CompactVSOut.SpirvBytes, "CompactVisRasterVS", "GPUDriven_CompactVis_VS");
        CDesc.PixelShader  = RHI.CreateShader(EShaderFrequency::Pixel,  CompactPSOut.SpirvBytes, "CompactVisRasterPS", "GPUDriven_CompactVis_PS");
        CDesc.ColorAttachmentFormats = { EPixelFormat::R32_UINT };
        CDesc.DepthAttachmentFormat = EPixelFormat::D32_SFLOAT;
        CDesc.CullMode = ECullMode::None;
        CDesc.bDepthTestEnable = true;
        CDesc.bDepthWriteEnable = true;
        CDesc.DepthCompareOp = ECompareOp::Greater;
        CDesc.DebugName = "GPUDriven_CompactVisRasterPSO";
        CompactVisRasterPSO = RHI.CreateGraphicsPipelineState(CDesc);
    }

    // M21-4: Compile true Task + Mesh Shader pipeline when hardware supports VK_EXT_mesh_shader
    bUseMeshShaderPath = false;
    if (RHI.GetCapabilities().bMeshShader && !GForceDisableMeshShader && BuildMeshTaskArgsPSO)
    {
        const auto MeshASOut = SCM.CompileShader({ "/Features/Visibility/GPUDriven/VisibilityMeshShader.usf", "MainAS", EShaderFrequency::Task });
        const auto MeshMSOut = SCM.CompileShader({ "/Features/Visibility/GPUDriven/VisibilityMeshShader.usf", "MainMS", EShaderFrequency::Mesh });
        const auto MeshPSOut = SCM.CompileShader({ "/Features/Visibility/GPUDriven/VisibilityMeshShader.usf", "MainPS", EShaderFrequency::Pixel });
        if (MeshASOut.bSuccess && MeshMSOut.bSuccess && MeshPSOut.bSuccess)
        {
            FRHIGraphicsPipelineDesc MDesc;
            MDesc.TaskShader  = RHI.CreateShader(EShaderFrequency::Task,  MeshASOut.SpirvBytes, "MainAS", "GPUDriven_VisMesh_AS");
            MDesc.MeshShader  = RHI.CreateShader(EShaderFrequency::Mesh,  MeshMSOut.SpirvBytes, "MainMS", "GPUDriven_VisMesh_MS");
            MDesc.PixelShader = RHI.CreateShader(EShaderFrequency::Pixel, MeshPSOut.SpirvBytes, "MainPS", "GPUDriven_VisMesh_PS");
            MDesc.ColorAttachmentFormats = { EPixelFormat::R32_UINT };
            MDesc.DepthAttachmentFormat = EPixelFormat::D32_SFLOAT;
            MDesc.CullMode = ECullMode::None;
            MDesc.bDepthTestEnable = true;
            MDesc.bDepthWriteEnable = true;
            MDesc.DepthCompareOp = ECompareOp::Greater;
            MDesc.DebugName = "GPUDriven_VisMeshPSO";
            VisMeshPSO = RHI.CreateGraphicsPipelineState(MDesc);
            if (VisMeshPSO)
            {
                bUseMeshShaderPath = true;
            }
        }
    }

    UNICORN_LOG(LogRDG, Display, "GPUDriven 可见性光栅化路径: %s (HardwareMeshShader=%d, ForceDisable=%d)",
        bUseMeshShaderPath ? "VK_EXT_mesh_shader (Task+Mesh)" : "Compute Triangle Compaction + Single DrawIndirect",
        RHI.GetCapabilities().bMeshShader ? 1 : 0,
        GForceDisableMeshShader ? 1 : 0);

    return Phase1CullPSO && Phase2CullPSO && CullBlockScanPSO && CullGlobalScanPSO && CullScatterPSO &&
           HiZMip0PSO && HiZDownsamplePSO && VisRasterPSO && VisResolvePSO &&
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
    CompactedIndexBuffer.reset();
    CompactedMetaBuffer.reset();
    CompactedDrawArgsBuffer.reset();
    CompactedTriCapacity = 0;
    OccludedListBuffer.reset();
    OccludedCountBuffer.reset();
    CullFlagsBuffer.reset();
    CullLocalPrefixBuffer.reset();
    CullBlockSumsBuffer.reset();
    CullBlockCapacity = 0;
    for (uint32 i = 0; i < GMaxFramesInFlight; ++i)
    {
        CameraMatrixBuffers[i].reset();
        CullReadbackBuffers[i].reset();
        ReadbackSlotTotal[i] = 0;
        bReadbackSlotReady[i] = false;
    }
    bHasCullStats.store(false, std::memory_order_release);
    BufferInstanceCapacity = 0;

    VisResolvePSO.reset();
    CompactVisRasterPSO.reset();
    VisMeshPSO.reset();
    VisRasterPSO.reset();
    CompactTrianglesPSO.reset();
    BuildMeshTaskArgsPSO.reset();
    HiZDownsamplePSO.reset();
    HiZMip0PSO.reset();
    CullScatterPSO.reset();
    CullGlobalScanPSO.reset();
    CullBlockScanPSO.reset();
    Phase2CullPSO.reset();
    Phase1CullPSO.reset();
    NearestClampSampler.reset();
    LinearRepeatSampler.reset();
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
        OccludedListBuffer && OccludedCountBuffer && CullFlagsBuffer && CullLocalPrefixBuffer && CullBlockSumsBuffer)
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
    if (!CompactedDrawArgsBuffer)
    {
        CompactedDrawArgsBuffer = RHI.CreateBuffer(
            { 16, 4,
              EBufferUsageFlags::StorageBuffer | EBufferUsageFlags::IndirectBuffer,
              "GPUDriven_CompactedDrawArgs" });
    }
    const uint32 ReqTris = std::max(65536u, NewCap * 124u);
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

    OccludedListBuffer = RHI.CreateBuffer(
        { NewCap * sizeof(uint32), sizeof(uint32),
          EBufferUsageFlags::StorageBuffer,
          "GPUDriven_OccludedList" });

    OccludedCountBuffer = RHI.CreateBuffer(
        { 16, 4,
          EBufferUsageFlags::StorageBuffer,
          "GPUDriven_OccludedCount" });

    CullFlagsBuffer = RHI.CreateBuffer(
        { static_cast<uint64>(NewCap) * sizeof(uint32), sizeof(uint32),
          EBufferUsageFlags::StorageBuffer,
          "GPUDriven_CullFlags" });

    CullLocalPrefixBuffer = RHI.CreateBuffer(
        { static_cast<uint64>(NewCap) * sizeof(uint32), sizeof(uint32),
          EBufferUsageFlags::StorageBuffer,
          "GPUDriven_CullLocalPrefix" });

    const uint32 NumBlocks = std::max(1u, (NewCap + 255u) / 256u);
    CullBlockSumsBuffer = RHI.CreateBuffer(
        { static_cast<uint64>(NumBlocks) * sizeof(uint32), sizeof(uint32),
          EBufferUsageFlags::StorageBuffer,
          "GPUDriven_CullBlockSums" });
    CullBlockCapacity = NumBlocks;

    BufferInstanceCapacity = NewCap;
}

FGBufferTargets FGPUDrivenVisibilityPass::AddToRDG(
    FRDGBuilder& Builder,
    FGPUScene& GPUScene,
    const FSceneView& View,
    FRDGTextureHandle* OutHiZHandle,
    uint64 FrameIndex,
    const FScene* SceneForSync)
{
    const uint32 W = static_cast<uint32>(std::max(1, View.ViewportSize.X));
    const uint32 H = static_cast<uint32>(std::max(1, View.ViewportSize.Y));
    const ETextureUsageFlags RTFlags = ETextureUsageFlags::RenderTarget | ETextureUsageFlags::Sampled;

    FGBufferTargets Out;
    Out.GBufferA     = Builder.CreateTexture("GBufferA",     { W, H, 1, 1, EPixelFormat::R8G8B8A8_UNORM,     RTFlags | ETextureUsageFlags::Storage });
    Out.GBufferB     = Builder.CreateTexture("GBufferB",     { W, H, 1, 1, EPixelFormat::R16G16B16A16_UNORM, RTFlags | ETextureUsageFlags::Storage });
    Out.GBufferC     = Builder.CreateTexture("GBufferC",     { W, H, 1, 1, EPixelFormat::R16G16B16A16_SFLOAT, RTFlags });
    Out.MotionVector = Builder.CreateTexture("MotionVector", { W, H, 1, 1, EPixelFormat::R16G16_SFLOAT,      RTFlags });
    Out.SceneDepth   = Builder.CreateTexture("SceneDepth",   { W, H, 1, 1, EPixelFormat::D32_SFLOAT,         ETextureUsageFlags::DepthStencil | ETextureUsageFlags::Sampled });

    if (!GDynamicRHI || !GPUScene.IsValid() || !Phase1CullPSO)
    {
        return Out;
    }

    EnsureHiZResources(*GDynamicRHI, W, H);
    const uint32 ClusterInstCount = GPUScene.GetTotalMeshletInstances();
    EnsureCullBuffers(*GDynamicRHI, ClusterInstCount);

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

    FRDGTextureHandle VisBuffer = Builder.CreateTexture("VisibilityBuffer",
        { W, H, 1, 1, EPixelFormat::R32_UINT, ETextureUsageFlags::RenderTarget | ETextureUsageFlags::Storage });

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

    // Helper lambda to record Hi-Z mip chain build
    auto RecordHiZBuild = [this, HiZW, HiZH, MipCount, W, H](FRHICommandList& Cmd, const FRHITextureRef& DepthTex, const FRHITextureRef& HiZTex)
    {
        // Mip 0: downsample full-res SceneDepth -> half-res HiZ Mip 0
        Cmd.SetComputePipeline(HiZMip0PSO);
        FHiZPushConstants PC0{ DepthTex->GetBindlessIndex(), HiZTex->GetMipBindlessUAVIndex(0), W, H, HiZW, HiZH };
        Cmd.SetPushConstants(&PC0, sizeof(PC0));
        Cmd.Dispatch((HiZW + 7u) / 8u, (HiZH + 7u) / 8u, 1u);

        // Mip 1..N-1: downsample within GENERAL layout separated by UAV->UAV memory barriers
        if (MipCount > 1)
        {
            Cmd.SetComputePipeline(HiZDownsamplePSO);
            uint32 PrevW = HiZW;
            uint32 PrevH = HiZH;
            for (uint32 Mip = 1; Mip < MipCount; ++Mip)
            {
                const uint32 DstW = std::max(1u, PrevW / 2);
                const uint32 DstH = std::max(1u, PrevH / 2);
                Cmd.RHIMemoryBarrier(ERHIAccess::UAVCompute, ERHIAccess::UAVCompute);
                FHiZPushConstants PCM{ HiZTex->GetMipBindlessUAVIndex(Mip - 1), HiZTex->GetMipBindlessUAVIndex(Mip), PrevW, PrevH, DstW, DstH };
                Cmd.SetPushConstants(&PCM, sizeof(PCM));
                Cmd.Dispatch((DstW + 7u) / 8u, (DstH + 7u) / 8u, 1u);
                PrevW = DstW;
                PrevH = DstH;
            }
        }
    };

    // ------------------------------------------------------------------------
    // Pass 1: Phase 1 Instance Culling (Frustum + Prev Hi-Z) + VisBuffer Raster
    const uint32 ReadbackSlot = static_cast<uint32>(FrameIndex % GMaxFramesInFlight);
    FRHIBufferRef ActiveReadbackBuf = CullReadbackBuffers[ReadbackSlot];

    // ------------------------------------------------------------------------
    // Pass 1: Phase 1 Frustum + Previous-Frame Hi-Z Culling & Raster
    // ------------------------------------------------------------------------
    Builder.AddPass("GPUDriven_Phase1_CullAndRaster", {},
        { { VisBuffer, ERHIAccess::RTV }, { Out.SceneDepth, ERHIAccess::DSVWrite } },
        [this, VisBuffer, Out, &GPUScene, SceneForSync, ActiveCamBuf, ActiveReadbackBuf, ReadbackSlot, CamData, View, PrevHiZTex, bUsePrevHiZ, InstCount, DispatchGroups, HiZW, HiZH, MipCount](FRDGPassExecuteContext& Ctx)
    {
        auto& Cmd = Ctx.RHICmdList;

        // Zero-stall readback: runs on RHIThread strictly AFTER ExecuteJob_RHIThread has already
        // waited on TimelineSemaphore for this slot and BEFORE the new CopyBuffer writes to it.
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

        // Upload camera matrices strictly on RHIThread after semaphore wait
        // (Instance transforms, TLAS, and dynamic emissive CDF are synced by FGPUScene::AddDynamicSyncToRDG)
        Cmd.UpdateBuffer(ActiveCamBuf, &CamData, sizeof(CamData));

        // Clear DrawCount and prepare deterministic stream compaction buffers
        Cmd.TransitionBuffer(DrawCountBuffer, ERHIAccess::IndirectArgs, ERHIAccess::UAVCompute);
        Cmd.TransitionBuffer(DrawArgsBuffer, ERHIAccess::IndirectArgs, ERHIAccess::UAVCompute);
        Cmd.TransitionBuffer(CullFlagsBuffer, ERHIAccess::UAVCompute, ERHIAccess::UAVCompute);
        Cmd.TransitionBuffer(CullLocalPrefixBuffer, ERHIAccess::UAVCompute, ERHIAccess::UAVCompute);
        Cmd.TransitionBuffer(CullBlockSumsBuffer, ERHIAccess::UAVCompute, ERHIAccess::UAVCompute);

        FCullPushConstants CullPC{};
        CullPC.CameraBufferIdx          = ActiveCamBuf->GetBindlessIndex();
        CullPC.bUsePrevVPForHiZ         = 1u; // Phase 1 tests against previous frame's Hi-Z using PrevViewProj
        CullPC.bEnableConeCull          = 0u; // Disabled to match CullMode::None double-sided geometry
        CullPC.InstanceBufferIdx        = GPUScene.InstanceBuffer->GetBindlessIndex();
        CullPC.MeshletBufferIdx         = GPUScene.MeshletBuffer->GetBindlessIndex();
        CullPC.MeshletInstanceBufferIdx = GPUScene.MeshletInstanceBuffer->GetBindlessIndex();
        CullPC.DrawArgsIdx              = DrawArgsBuffer->GetBindlessIndex();
        CullPC.DrawCountIdx             = DrawCountBuffer->GetBindlessIndex();
        CullPC.OccludedListIdx          = CullFlagsBuffer->GetBindlessIndex();
        CullPC.OccludedCountIdx         = CullLocalPrefixBuffer->GetBindlessIndex();
        CullPC.HiZTexIdx                = PrevHiZTex ? PrevHiZTex->GetBindlessIndex() : 0u;
        CullPC.SamplerIdx               = NearestClampSampler->GetBindlessIndex();
        CullPC.MeshletInstanceCount     = InstCount;
        CullPC.PackHiZWH                = (HiZW & 0xFFFFu) | ((HiZH & 0xFFFFu) << 16u);
        CullPC.PackHiZMipUse            = (MipCount & 0xFFFFu) | ((bUsePrevHiZ ? 1u : 0u) << 16u);
        CullPC.CullBlockSumsIdx         = CullBlockSumsBuffer->GetBindlessIndex();

        // 1. Classify each cluster: 0=frustum culled, 1=visible, 2=Hi-Z occluded
        Cmd.SetComputePipeline(Phase1CullPSO);
        Cmd.SetPushConstants(&CullPC, sizeof(CullPC));
        Cmd.Dispatch(DispatchGroups, 1u, 1u);

        // 2. Deterministic block-level exclusive scan
        Cmd.RHIMemoryBarrier(ERHIAccess::UAVCompute, ERHIAccess::UAVCompute);
        Cmd.SetComputePipeline(CullBlockScanPSO);
        Cmd.SetPushConstants(&CullPC, sizeof(CullPC));
        Cmd.Dispatch(DispatchGroups, 1u, 1u);

        // 3. Global block-sum scan -> writes final DrawCountBuffer[0]
        Cmd.RHIMemoryBarrier(ERHIAccess::UAVCompute, ERHIAccess::UAVCompute);
        Cmd.SetComputePipeline(CullGlobalScanPSO);
        Cmd.SetPushConstants(&CullPC, sizeof(CullPC));
        Cmd.Dispatch(1u, 1u, 1u);

        // 4. Deterministic ascending scatter into DrawArgsBuffer
        Cmd.RHIMemoryBarrier(ERHIAccess::UAVCompute, ERHIAccess::UAVCompute);
        Cmd.SetComputePipeline(CullScatterPSO);
        Cmd.SetPushConstants(&CullPC, sizeof(CullPC));
        Cmd.Dispatch(DispatchGroups, 1u, 1u);

        Cmd.TransitionBuffer(DrawArgsBuffer, ERHIAccess::UAVCompute, ERHIAccess::IndirectArgs);
        if (ActiveReadbackBuf)
        {
            Cmd.TransitionBuffer(DrawCountBuffer, ERHIAccess::UAVCompute, ERHIAccess::CopySrc);
            Cmd.CopyBuffer(DrawCountBuffer, 0, ActiveReadbackBuf, 0, 4);
            Cmd.TransitionBuffer(DrawCountBuffer, ERHIAccess::CopySrc, ERHIAccess::SRVCompute);
        }
        else
        {
            Cmd.TransitionBuffer(DrawCountBuffer, ERHIAccess::UAVCompute, ERHIAccess::SRVCompute);
        }

        const bool bMeshNow = bUseMeshShaderPath && VisMeshPSO && BuildMeshTaskArgsPSO &&
                              GPUScene.MeshletUniqueVerticesBuffer && GPUScene.MeshletLocalTrianglesBuffer;
        if (bMeshNow)
        {
            Cmd.TransitionBuffer(MeshTaskArgsBuffer, ERHIAccess::IndirectArgs, ERHIAccess::UAVCompute);
            FCompactPC CPC{};
            CPC.VisibleCountIdx = DrawCountBuffer->GetBindlessIndex();
            CPC.MeshTaskArgsIdx = MeshTaskArgsBuffer->GetBindlessIndex();
            Cmd.SetComputePipeline(BuildMeshTaskArgsPSO);
            Cmd.SetPushConstants(&CPC, sizeof(CPC));
            Cmd.Dispatch(1u, 1u, 1u);
            Cmd.TransitionBuffer(MeshTaskArgsBuffer, ERHIAccess::UAVCompute, ERHIAccess::IndirectArgs);
            Cmd.TransitionBuffer(DrawArgsBuffer, ERHIAccess::IndirectArgs, ERHIAccess::SRVCompute);

            FRHIRenderingInfo Info;
            Info.RenderArea = View.ViewportSize;
            Info.ColorAttachments = {
                { Ctx.GetTexture(VisBuffer), ELoadOp::Clear, EStoreOp::Store, FLinearColor(0, 0, 0, 0) }
            };
            Info.DepthAttachment = { Ctx.GetTexture(Out.SceneDepth), ELoadOp::Clear, EStoreOp::Store, 0.0f };

            Cmd.BeginRendering(Info);
            Cmd.SetViewport(0, 0, static_cast<float>(View.ViewportSize.X), static_cast<float>(View.ViewportSize.Y));
            Cmd.SetScissor(0, 0, static_cast<uint32>(View.ViewportSize.X), static_cast<uint32>(View.ViewportSize.Y));
            Cmd.SetGraphicsPipeline(VisMeshPSO);

            FMeshVisPC MPC{};
            std::memcpy(MPC.ViewProj, View.ViewProjMatrix.Data(), sizeof(MPC.ViewProj));
            MPC.InstanceBufferIdx        = GPUScene.InstanceBuffer->GetBindlessIndex();
            MPC.MeshletBufferIdx         = GPUScene.MeshletBuffer->GetBindlessIndex();
            MPC.MeshletInstanceBufferIdx = GPUScene.MeshletInstanceBuffer->GetBindlessIndex();
            MPC.MaterialBufferIdx        = GPUScene.MaterialBuffer->GetBindlessIndex();
            MPC.LinearSamplerIdx         = LinearRepeatSampler->GetBindlessIndex();
            MPC.VertexPoolIdx            = GPUScene.VertexPoolBuffer->GetBindlessIndex();
            MPC.UniqueVertBufIdx         = GPUScene.MeshletUniqueVerticesBuffer->GetBindlessIndex();
            MPC.LocalTriBufIdx           = GPUScene.MeshletLocalTrianglesBuffer->GetBindlessIndex();
            MPC.VisibleListIdx           = DrawArgsBuffer->GetBindlessIndex();
            MPC.VisibleCountIdx          = DrawCountBuffer->GetBindlessIndex();
            MPC.OverrideBufferIdx        = GPUScene.GetActiveInstanceOverrideBuffer()
                                           ? GPUScene.GetActiveInstanceOverrideBuffer()->GetBindlessIndex()
                                           : 0xFFFFFFFFu;
            Cmd.SetPushConstants(&MPC, sizeof(MPC));
            Cmd.DrawMeshTasksIndirect(MeshTaskArgsBuffer, 0, 1, sizeof(FGPUDrawMeshTasksIndirectCommand));
            Cmd.EndRendering();
        }
        else
        {
            const uint32 InitArgs[4]{ 0u, 1u, 0u, 0u };
            Cmd.TransitionBuffer(CompactedDrawArgsBuffer, ERHIAccess::IndirectArgs, ERHIAccess::CopyDst);
            Cmd.UpdateBuffer(CompactedDrawArgsBuffer, InitArgs, sizeof(InitArgs));
            Cmd.TransitionBuffer(CompactedDrawArgsBuffer, ERHIAccess::CopyDst, ERHIAccess::UAVCompute);
            Cmd.TransitionBuffer(CompactedIndexBuffer, ERHIAccess::SRVGraphics, ERHIAccess::UAVCompute);
            Cmd.TransitionBuffer(CompactedMetaBuffer, ERHIAccess::SRVGraphics, ERHIAccess::UAVCompute);
            Cmd.TransitionBuffer(DrawArgsBuffer, ERHIAccess::IndirectArgs, ERHIAccess::SRVCompute);

            FCompactPC CPC{};
            std::memcpy(CPC.ViewProj, View.ViewProjMatrix.Data(), sizeof(CPC.ViewProj));
            CPC.InstanceBufferIdx        = GPUScene.InstanceBuffer->GetBindlessIndex();
            CPC.MeshletBufferIdx         = GPUScene.MeshletBuffer->GetBindlessIndex();
            CPC.MeshletInstanceBufferIdx = GPUScene.MeshletInstanceBuffer->GetBindlessIndex();
            CPC.VertexPoolIdx            = GPUScene.VertexPoolBuffer->GetBindlessIndex();
            CPC.IndexPoolIdx             = GPUScene.IndexPoolBuffer->GetBindlessIndex();
            CPC.VisibleListIdx           = DrawArgsBuffer->GetBindlessIndex();
            CPC.VisibleCountIdx          = DrawCountBuffer->GetBindlessIndex();
            CPC.CompactedIndexBufIdx     = CompactedIndexBuffer->GetBindlessIndex();
            CPC.CompactedMetaBufIdx      = CompactedMetaBuffer->GetBindlessIndex();
            CPC.CompactedDrawArgsIdx     = CompactedDrawArgsBuffer->GetBindlessIndex();
            CPC.MaterialBufferIdx        = GPUScene.MaterialBuffer->GetBindlessIndex();
            CPC.LinearSamplerIdx         = LinearRepeatSampler->GetBindlessIndex();
            CPC.PackViewportWH           = (static_cast<uint32>(View.ViewportSize.X) & 0xFFFFu) |
                                           ((static_cast<uint32>(View.ViewportSize.Y) & 0xFFFFu) << 16u);
            CPC.OverrideBufferIdx        = GPUScene.GetActiveInstanceOverrideBuffer()
                                           ? GPUScene.GetActiveInstanceOverrideBuffer()->GetBindlessIndex()
                                           : 0xFFFFFFFFu;
            CPC.MaxCompactedTris         = CompactedTriCapacity;
            Cmd.SetComputePipeline(CompactTrianglesPSO);
            Cmd.SetPushConstants(&CPC, sizeof(CPC));
            Cmd.Dispatch(InstCount, 1u, 1u);

            Cmd.TransitionBuffer(CompactedDrawArgsBuffer, ERHIAccess::UAVCompute, ERHIAccess::IndirectArgs);
            Cmd.TransitionBuffer(CompactedIndexBuffer, ERHIAccess::UAVCompute, ERHIAccess::SRVGraphics);
            Cmd.TransitionBuffer(CompactedMetaBuffer, ERHIAccess::UAVCompute, ERHIAccess::SRVGraphics);

            FRHIRenderingInfo Info;
            Info.RenderArea = View.ViewportSize;
            Info.ColorAttachments = {
                { Ctx.GetTexture(VisBuffer), ELoadOp::Clear, EStoreOp::Store, FLinearColor(0, 0, 0, 0) }
            };
            Info.DepthAttachment = { Ctx.GetTexture(Out.SceneDepth), ELoadOp::Clear, EStoreOp::Store, 0.0f };

            Cmd.BeginRendering(Info);
            Cmd.SetViewport(0, 0, static_cast<float>(View.ViewportSize.X), static_cast<float>(View.ViewportSize.Y));
            Cmd.SetScissor(0, 0, static_cast<uint32>(View.ViewportSize.X), static_cast<uint32>(View.ViewportSize.Y));
            Cmd.SetGraphicsPipeline(CompactVisRasterPSO);
            Cmd.SetPushConstants(&CPC, sizeof(CPC));
            Cmd.DrawIndirect(CompactedDrawArgsBuffer, 0, 1, 16);
            Cmd.EndRendering();
        }
    });

    // ------------------------------------------------------------------------
    // Pass 2: Build Phase 1 Hi-Z Pyramid
    // ------------------------------------------------------------------------
    Builder.AddPass("GPUDriven_BuildHiZ_Phase1",
        { { Out.SceneDepth, ERHIAccess::SRVCompute } },
        { { CurrHiZHandle, ERHIAccess::UAVCompute } },
        [RecordHiZBuild, Out, CurrHiZHandle](FRDGPassExecuteContext& Ctx)
    {
        RecordHiZBuild(Ctx.RHICmdList, Ctx.GetTexture(Out.SceneDepth), Ctx.GetTexture(CurrHiZHandle));
    });

    // ------------------------------------------------------------------------
    // Pass 3: Phase 2 Disocclusion Culling (using fresh Hi-Z) + Append Raster
    // ------------------------------------------------------------------------
    Builder.AddPass("GPUDriven_Phase2_Disocclusion",
        { { CurrHiZHandle, ERHIAccess::SRVCompute } },
        { { VisBuffer, ERHIAccess::RTV }, { Out.SceneDepth, ERHIAccess::DSVWrite } },
        [this, VisBuffer, Out, CurrHiZHandle, &GPUScene, ActiveCamBuf, ActiveReadbackBuf, View, InstCount, DispatchGroups, HiZW, HiZH, MipCount](FRDGPassExecuteContext& Ctx)
    {
        auto& Cmd = Ctx.RHICmdList;

        Cmd.TransitionBuffer(DrawCountBuffer, ERHIAccess::IndirectArgs, ERHIAccess::UAVCompute);
        Cmd.TransitionBuffer(DrawArgsBuffer, ERHIAccess::IndirectArgs, ERHIAccess::UAVCompute);
        Cmd.TransitionBuffer(CullFlagsBuffer, ERHIAccess::UAVCompute, ERHIAccess::UAVCompute);
        Cmd.TransitionBuffer(CullLocalPrefixBuffer, ERHIAccess::UAVCompute, ERHIAccess::UAVCompute);
        Cmd.TransitionBuffer(CullBlockSumsBuffer, ERHIAccess::UAVCompute, ERHIAccess::UAVCompute);

        FCullPushConstants CullPC{};
        CullPC.CameraBufferIdx          = ActiveCamBuf->GetBindlessIndex();
        CullPC.bUsePrevVPForHiZ         = 0u; // Phase 2 tests against current frame's Hi-Z using CurrViewProj
        CullPC.bEnableConeCull          = 0u;
        CullPC.InstanceBufferIdx        = GPUScene.InstanceBuffer->GetBindlessIndex();
        CullPC.MeshletBufferIdx         = GPUScene.MeshletBuffer->GetBindlessIndex();
        CullPC.MeshletInstanceBufferIdx = GPUScene.MeshletInstanceBuffer->GetBindlessIndex();
        CullPC.DrawArgsIdx              = DrawArgsBuffer->GetBindlessIndex();
        CullPC.DrawCountIdx             = DrawCountBuffer->GetBindlessIndex();
        CullPC.OccludedListIdx          = CullFlagsBuffer->GetBindlessIndex();
        CullPC.OccludedCountIdx         = CullLocalPrefixBuffer->GetBindlessIndex();
        CullPC.HiZTexIdx                = Ctx.GetTexture(CurrHiZHandle)->GetBindlessIndex();
        CullPC.SamplerIdx               = NearestClampSampler->GetBindlessIndex();
        CullPC.MeshletInstanceCount     = InstCount;
        CullPC.PackHiZWH                = (HiZW & 0xFFFFu) | ((HiZH & 0xFFFFu) << 16u);
        CullPC.PackHiZMipUse            = (MipCount & 0xFFFFu) | (1u << 16u);
        CullPC.CullBlockSumsIdx         = CullBlockSumsBuffer->GetBindlessIndex();

        // 1. Re-test only clusters flagged as Hi-Z occluded (2u) in Phase 1
        Cmd.SetComputePipeline(Phase2CullPSO);
        Cmd.SetPushConstants(&CullPC, sizeof(CullPC));
        Cmd.Dispatch(DispatchGroups, 1u, 1u);

        // 2. Deterministic block-level exclusive scan
        Cmd.RHIMemoryBarrier(ERHIAccess::UAVCompute, ERHIAccess::UAVCompute);
        Cmd.SetComputePipeline(CullBlockScanPSO);
        Cmd.SetPushConstants(&CullPC, sizeof(CullPC));
        Cmd.Dispatch(DispatchGroups, 1u, 1u);

        // 3. Global block-sum scan -> writes final DrawCountBuffer[0]
        Cmd.RHIMemoryBarrier(ERHIAccess::UAVCompute, ERHIAccess::UAVCompute);
        Cmd.SetComputePipeline(CullGlobalScanPSO);
        Cmd.SetPushConstants(&CullPC, sizeof(CullPC));
        Cmd.Dispatch(1u, 1u, 1u);

        // 4. Deterministic ascending scatter into DrawArgsBuffer
        Cmd.RHIMemoryBarrier(ERHIAccess::UAVCompute, ERHIAccess::UAVCompute);
        Cmd.SetComputePipeline(CullScatterPSO);
        Cmd.SetPushConstants(&CullPC, sizeof(CullPC));
        Cmd.Dispatch(DispatchGroups, 1u, 1u);

        Cmd.TransitionBuffer(DrawArgsBuffer, ERHIAccess::UAVCompute, ERHIAccess::IndirectArgs);
        if (ActiveReadbackBuf)
        {
            Cmd.TransitionBuffer(DrawCountBuffer, ERHIAccess::UAVCompute, ERHIAccess::CopySrc);
            Cmd.CopyBuffer(DrawCountBuffer, 0, ActiveReadbackBuf, 4, 4);
            Cmd.TransitionBuffer(DrawCountBuffer, ERHIAccess::CopySrc, ERHIAccess::SRVCompute);
        }
        else
        {
            Cmd.TransitionBuffer(DrawCountBuffer, ERHIAccess::UAVCompute, ERHIAccess::SRVCompute);
        }

        const bool bMeshNow = bUseMeshShaderPath && VisMeshPSO && BuildMeshTaskArgsPSO &&
                              GPUScene.MeshletUniqueVerticesBuffer && GPUScene.MeshletLocalTrianglesBuffer;
        if (bMeshNow)
        {
            Cmd.TransitionBuffer(MeshTaskArgsBuffer, ERHIAccess::IndirectArgs, ERHIAccess::UAVCompute);
            FCompactPC CPC{};
            CPC.VisibleCountIdx = DrawCountBuffer->GetBindlessIndex();
            CPC.MeshTaskArgsIdx = MeshTaskArgsBuffer->GetBindlessIndex();
            Cmd.SetComputePipeline(BuildMeshTaskArgsPSO);
            Cmd.SetPushConstants(&CPC, sizeof(CPC));
            Cmd.Dispatch(1u, 1u, 1u);
            Cmd.TransitionBuffer(MeshTaskArgsBuffer, ERHIAccess::UAVCompute, ERHIAccess::IndirectArgs);
            Cmd.TransitionBuffer(DrawArgsBuffer, ERHIAccess::IndirectArgs, ERHIAccess::SRVCompute);

            FRHIRenderingInfo Info;
            Info.RenderArea = View.ViewportSize;
            Info.ColorAttachments = {
                { Ctx.GetTexture(VisBuffer), ELoadOp::Load, EStoreOp::Store }
            };
            Info.DepthAttachment = { Ctx.GetTexture(Out.SceneDepth), ELoadOp::Load, EStoreOp::Store, 0.0f };

            Cmd.BeginRendering(Info);
            Cmd.SetViewport(0, 0, static_cast<float>(View.ViewportSize.X), static_cast<float>(View.ViewportSize.Y));
            Cmd.SetScissor(0, 0, static_cast<uint32>(View.ViewportSize.X), static_cast<uint32>(View.ViewportSize.Y));
            Cmd.SetGraphicsPipeline(VisMeshPSO);

            FMeshVisPC MPC{};
            std::memcpy(MPC.ViewProj, View.ViewProjMatrix.Data(), sizeof(MPC.ViewProj));
            MPC.InstanceBufferIdx        = GPUScene.InstanceBuffer->GetBindlessIndex();
            MPC.MeshletBufferIdx         = GPUScene.MeshletBuffer->GetBindlessIndex();
            MPC.MeshletInstanceBufferIdx = GPUScene.MeshletInstanceBuffer->GetBindlessIndex();
            MPC.MaterialBufferIdx        = GPUScene.MaterialBuffer->GetBindlessIndex();
            MPC.LinearSamplerIdx         = LinearRepeatSampler->GetBindlessIndex();
            MPC.VertexPoolIdx            = GPUScene.VertexPoolBuffer->GetBindlessIndex();
            MPC.UniqueVertBufIdx         = GPUScene.MeshletUniqueVerticesBuffer->GetBindlessIndex();
            MPC.LocalTriBufIdx           = GPUScene.MeshletLocalTrianglesBuffer->GetBindlessIndex();
            MPC.VisibleListIdx           = DrawArgsBuffer->GetBindlessIndex();
            MPC.VisibleCountIdx          = DrawCountBuffer->GetBindlessIndex();
            MPC.OverrideBufferIdx        = GPUScene.GetActiveInstanceOverrideBuffer()
                                           ? GPUScene.GetActiveInstanceOverrideBuffer()->GetBindlessIndex()
                                           : 0xFFFFFFFFu;
            Cmd.SetPushConstants(&MPC, sizeof(MPC));
            Cmd.DrawMeshTasksIndirect(MeshTaskArgsBuffer, 0, 1, sizeof(FGPUDrawMeshTasksIndirectCommand));
            Cmd.EndRendering();
        }
        else
        {
            const uint32 InitArgs[4]{ 0u, 1u, 0u, 0u };
            Cmd.TransitionBuffer(CompactedDrawArgsBuffer, ERHIAccess::IndirectArgs, ERHIAccess::CopyDst);
            Cmd.UpdateBuffer(CompactedDrawArgsBuffer, InitArgs, sizeof(InitArgs));
            Cmd.TransitionBuffer(CompactedDrawArgsBuffer, ERHIAccess::CopyDst, ERHIAccess::UAVCompute);
            Cmd.TransitionBuffer(CompactedIndexBuffer, ERHIAccess::SRVGraphics, ERHIAccess::UAVCompute);
            Cmd.TransitionBuffer(CompactedMetaBuffer, ERHIAccess::SRVGraphics, ERHIAccess::UAVCompute);
            Cmd.TransitionBuffer(DrawArgsBuffer, ERHIAccess::IndirectArgs, ERHIAccess::SRVCompute);

            FCompactPC CPC{};
            std::memcpy(CPC.ViewProj, View.ViewProjMatrix.Data(), sizeof(CPC.ViewProj));
            CPC.InstanceBufferIdx        = GPUScene.InstanceBuffer->GetBindlessIndex();
            CPC.MeshletBufferIdx         = GPUScene.MeshletBuffer->GetBindlessIndex();
            CPC.MeshletInstanceBufferIdx = GPUScene.MeshletInstanceBuffer->GetBindlessIndex();
            CPC.VertexPoolIdx            = GPUScene.VertexPoolBuffer->GetBindlessIndex();
            CPC.IndexPoolIdx             = GPUScene.IndexPoolBuffer->GetBindlessIndex();
            CPC.VisibleListIdx           = DrawArgsBuffer->GetBindlessIndex();
            CPC.VisibleCountIdx          = DrawCountBuffer->GetBindlessIndex();
            CPC.CompactedIndexBufIdx     = CompactedIndexBuffer->GetBindlessIndex();
            CPC.CompactedMetaBufIdx      = CompactedMetaBuffer->GetBindlessIndex();
            CPC.CompactedDrawArgsIdx     = CompactedDrawArgsBuffer->GetBindlessIndex();
            CPC.MaterialBufferIdx        = GPUScene.MaterialBuffer->GetBindlessIndex();
            CPC.LinearSamplerIdx         = LinearRepeatSampler->GetBindlessIndex();
            CPC.PackViewportWH           = (static_cast<uint32>(View.ViewportSize.X) & 0xFFFFu) |
                                           ((static_cast<uint32>(View.ViewportSize.Y) & 0xFFFFu) << 16u);
            CPC.OverrideBufferIdx        = GPUScene.GetActiveInstanceOverrideBuffer()
                                           ? GPUScene.GetActiveInstanceOverrideBuffer()->GetBindlessIndex()
                                           : 0xFFFFFFFFu;
            CPC.MaxCompactedTris         = CompactedTriCapacity;
            Cmd.SetComputePipeline(CompactTrianglesPSO);
            Cmd.SetPushConstants(&CPC, sizeof(CPC));
            Cmd.Dispatch(InstCount, 1u, 1u);

            Cmd.TransitionBuffer(CompactedDrawArgsBuffer, ERHIAccess::UAVCompute, ERHIAccess::IndirectArgs);
            Cmd.TransitionBuffer(CompactedIndexBuffer, ERHIAccess::UAVCompute, ERHIAccess::SRVGraphics);
            Cmd.TransitionBuffer(CompactedMetaBuffer, ERHIAccess::UAVCompute, ERHIAccess::SRVGraphics);

            FRHIRenderingInfo Info;
            Info.RenderArea = View.ViewportSize;
            Info.ColorAttachments = {
                { Ctx.GetTexture(VisBuffer), ELoadOp::Load, EStoreOp::Store }
            };
            Info.DepthAttachment = { Ctx.GetTexture(Out.SceneDepth), ELoadOp::Load, EStoreOp::Store, 0.0f };

            Cmd.BeginRendering(Info);
            Cmd.SetViewport(0, 0, static_cast<float>(View.ViewportSize.X), static_cast<float>(View.ViewportSize.Y));
            Cmd.SetScissor(0, 0, static_cast<uint32>(View.ViewportSize.X), static_cast<uint32>(View.ViewportSize.Y));
            Cmd.SetGraphicsPipeline(CompactVisRasterPSO);
            Cmd.SetPushConstants(&CPC, sizeof(CPC));
            Cmd.DrawIndirect(CompactedDrawArgsBuffer, 0, 1, 16);
            Cmd.EndRendering();
        }
    });

    // ------------------------------------------------------------------------
    // Pass 4: Build Final Hi-Z Pyramid (for next frame Phase 1 & SSGI)
    // ------------------------------------------------------------------------
    Builder.AddPass("GPUDriven_BuildHiZ_Final",
        { { Out.SceneDepth, ERHIAccess::SRVCompute } },
        { { CurrHiZHandle, ERHIAccess::UAVCompute } },
        [RecordHiZBuild, Out, CurrHiZHandle](FRDGPassExecuteContext& Ctx)
    {
        RecordHiZBuild(Ctx.RHICmdList, Ctx.GetTexture(Out.SceneDepth), Ctx.GetTexture(CurrHiZHandle));
    });

    // ------------------------------------------------------------------------
    // Pass 5: Visibility Resolve -> Standardized G-Buffer A/B/C + MotionVector
    // ------------------------------------------------------------------------
    Builder.AddPass("GPUDriven_VisibilityResolve",
        { { VisBuffer, ERHIAccess::UAVGraphics } },
        { { Out.GBufferA, ERHIAccess::RTV }, { Out.GBufferB, ERHIAccess::RTV },
          { Out.GBufferC, ERHIAccess::RTV }, { Out.MotionVector, ERHIAccess::RTV } },
        [this, VisBuffer, Out, &GPUScene, ActiveCamBuf, View, W, H](FRDGPassExecuteContext& Ctx)
    {
        auto& Cmd = Ctx.RHICmdList;

        FRHIRenderingInfo Info;
        Info.RenderArea = View.ViewportSize;
        Info.ColorAttachments = {
            { Ctx.GetTexture(Out.GBufferA),     ELoadOp::Clear, EStoreOp::Store, FLinearColor(0, 0, 0, 0) },
            { Ctx.GetTexture(Out.GBufferB),     ELoadOp::Clear, EStoreOp::Store, FLinearColor(0.5f, 0.5f, 0.5f, 0.5f) },
            { Ctx.GetTexture(Out.GBufferC),     ELoadOp::Clear, EStoreOp::Store, FLinearColor(0, 0, 0, 1) },
            { Ctx.GetTexture(Out.MotionVector), ELoadOp::Clear, EStoreOp::Store, FLinearColor(0, 0, 0, 0) }
        };

        Cmd.BeginRendering(Info);
        Cmd.SetViewport(0, 0, static_cast<float>(W), static_cast<float>(H));
        Cmd.SetScissor(0, 0, W, H);
        Cmd.SetGraphicsPipeline(VisResolvePSO);

        FResolvePC RPC{};
        RPC.CameraBufferIdx          = ActiveCamBuf->GetBindlessIndex();
        RPC.VisBufferUavIdx          = Ctx.GetTexture(VisBuffer)->GetBindlessUAVIndex();
        RPC.InstanceBufferIdx        = GPUScene.InstanceBuffer->GetBindlessIndex();
        RPC.MeshletBufferIdx         = GPUScene.MeshletBuffer->GetBindlessIndex();
        RPC.MeshletInstanceBufferIdx = GPUScene.MeshletInstanceBuffer->GetBindlessIndex();
        RPC.VertexPoolIdx            = GPUScene.VertexPoolBuffer->GetBindlessIndex();
        RPC.IndexPoolIdx             = GPUScene.IndexPoolBuffer->GetBindlessIndex();
        RPC.MaterialBufferIdx        = GPUScene.MaterialBuffer->GetBindlessIndex();
        RPC.LinearSamplerIdx         = LinearRepeatSampler->GetBindlessIndex();
        RPC.ViewportWidth            = W;
        RPC.ViewportHeight           = H;
        RPC.OverrideBufferIdx        = GPUScene.GetActiveInstanceOverrideBuffer()
                                       ? GPUScene.GetActiveInstanceOverrideBuffer()->GetBindlessIndex()
                                       : 0xFFFFFFFFu;
        Cmd.SetPushConstants(&RPC, sizeof(RPC));

        Cmd.Draw(3, 1, 0, 0);
        Cmd.EndRendering();
    });

    // Advance Hi-Z ping-pong state for next frame
    HiZReadIdx = WriteIdx;
    bHasPrevHiZ = true;

    return Out;
}
