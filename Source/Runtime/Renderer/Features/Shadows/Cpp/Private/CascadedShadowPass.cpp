#include "CascadedShadowPass.h"
#include "VirtualShadowMapPass.h"
#include "GPUDrivenVisibilityPass.h"
#include "GPUScene.h"
#include "SkeletalSkinningPass.h"
#include "DynamicRHI.h"
#include "ShaderCompiler.h"
#include "SharedGpuTypes.h"

namespace
{
    struct FCSMDepthPC
    {
        float LightMVP[16];
        uint32 AlbedoTexIdx = 0xFFFFu;
        uint32 SamplerIdx = 0u;
        float AlphaCutoff = 0.5f;
        uint32 Flags = 0u;
    };
    static_assert(sizeof(FCSMDepthPC) == 80, "FCSMDepthPC must be 80 bytes");

    struct FShadowCullPC
    {
        uint32 ShadowViewsBufIdx = 0u;
        uint32 ViewIndex = 0u;
        uint32 InstanceBufferIdx = 0u;
        uint32 MeshletBufferIdx = 0u;
        uint32 MeshletInstanceBufferIdx = 0u;
        uint32 VisibleListOrArgsIdx = 0u;
        uint32 VisibleCountIdx = 0u;
        uint32 MeshTaskArgsIdx = 0u;
        uint32 MeshletInstanceCount = 0u;
        uint32 bEmitDrawIndexedArgs = 0u;
        uint32 FirstViewIndex = 0u;
        uint32 PerViewSlotCapacity = 0u;
        uint32 bParallelMultiView = 0u;
        uint32 MaskedListOrArgsIdx = 0u;
        uint32 MaskedCountIdx = 0u;
        uint32 MaskedMeshTaskArgsIdx = 0u;
    };
    static_assert(sizeof(FShadowCullPC) == 64, "FShadowCullPC must be 64 bytes");

    struct FShadowDrawPC
    {
        uint32 ShadowViewsBufIdx = 0u;
        uint32 ViewIndex = 0u;
        uint32 InstanceBufferIdx = 0u;
        uint32 MeshletBufferIdx = 0u;
        uint32 MeshletInstanceBufferIdx = 0u;
        uint32 MaterialBufferIdx = 0u;
        uint32 LinearSamplerIdx = 0u;
        uint32 VertexPoolIdx = 0u;
        uint32 UniqueVertBufIdx = 0u;
        uint32 LocalTriBufIdx = 0u;
        uint32 VisibleListIdx = 0u;
        uint32 VisibleCountIdx = 0u;
        uint32 VisibleListBaseElem = 0u;
        uint32 VisibleCountElemIdx = 0u;
    };
    static_assert(sizeof(FShadowDrawPC) == 56, "FShadowDrawPC must be 56 bytes");

    FMatrix ComputeCascadeViewProj(
        const FSceneView& View,
        const FVector& LightRayDir,
        float SplitNear,
        float SplitFar,
        uint32 QuadrantRes,
        float BackOffset,
        float& OutTexelWorld,
        float& OutDepthRange,
        FVector& OutEyePos)
    {
        const FMatrix InvVP = View.InvViewProjMatrixUnjittered;
        const FVector CornersNDC[8] = {
            { -1, -1, 1 }, { 1, -1, 1 }, { -1, 1, 1 }, { 1, 1, 1 },
            { -1, -1, 0 }, { 1, -1, 0 }, { -1, 1, 0 }, { 1, 1, 0 }
        };
        FVector WorldNear[4];
        FVector RayDirs[4];
        for (int i = 0; i < 4; ++i)
        {
            const FVector4 PN = InvVP.TransformFVector4(FVector4(CornersNDC[i].X, CornersNDC[i].Y, 1.0f, 1.0f));
            WorldNear[i] = FVector(PN.X, PN.Y, PN.Z) * (1.0f / std::max(PN.W, 1e-5f));
            const FVector4 PF = InvVP.TransformFVector4(FVector4(CornersNDC[i].X, CornersNDC[i].Y, 0.5f, 1.0f));
            const FVector WorldMid = FVector(PF.X, PF.Y, PF.Z) * (1.0f / std::max(PF.W, 1e-5f));
            RayDirs[i] = (WorldMid - WorldNear[i]).GetSafeNormal();
        }

        const FVector CamForward = (RayDirs[0] + RayDirs[1] + RayDirs[2] + RayDirs[3]).GetSafeNormal();
        const float CamNear = std::max(1.0f, View.NearZ);
        const float DN = std::max(0.0f, SplitNear - CamNear);
        const float DF = std::max(0.0f, SplitFar - CamNear);

        FVector SlicePts[8];
        FVector Center = FVector::ZeroVector();
        for (int i = 0; i < 4; ++i)
        {
            const float CosAngle = std::max(0.1f, FVector::DotProduct(RayDirs[i], CamForward));
            SlicePts[i]     = WorldNear[i] + RayDirs[i] * (DN / CosAngle);
            SlicePts[i + 4] = WorldNear[i] + RayDirs[i] * (DF / CosAngle);
            Center = Center + SlicePts[i] + SlicePts[i + 4];
        }
        Center = Center * (1.0f / 8.0f);

        float Radius = 100.0f;
        for (int i = 0; i < 8; ++i)
        {
            Radius = std::max(Radius, (SlicePts[i] - Center).Size());
        }
        Radius = std::ceil(Radius / 16.0f) * 16.0f;

        const FVector Dir = LightRayDir.GetSafeNormal();
        const FVector UpHint = (std::abs(FVector::DotProduct(Dir, FVector::UpVector())) > 0.96f)
            ? FVector(0.0f, 1.0f, 0.0f)
            : FVector::UpVector();

        const FMatrix LightOriginView = FMatrix::LookAtLH(FVector::ZeroVector(), Dir, UpHint);
        const FVector CenterLS = LightOriginView.TransformPosition(Center);
        const float TexelWorld = (Radius * 2.0f) / static_cast<float>(QuadrantRes);
        const float SnappedX = std::floor(CenterLS.X / TexelWorld) * TexelWorld;
        const float SnappedY = std::floor(CenterLS.Y / TexelWorld) * TexelWorld;
        const FMatrix InvLightOriginView = LightOriginView.Inverted();
        const FVector SnappedCenter = InvLightOriginView.TransformPosition(FVector(SnappedX, SnappedY, CenterLS.Z));

        const float DepthRange = Radius * 2.0f + BackOffset + 1000.0f;
        OutTexelWorld = TexelWorld;
        OutDepthRange = DepthRange - 10.0f;
        OutEyePos = SnappedCenter - Dir * (Radius + BackOffset);
        const FMatrix LightView = FMatrix::LookAtLH(OutEyePos, SnappedCenter, UpHint);
        const FMatrix LightProj = FMatrix::OrthoReversedZ(-Radius, Radius, -Radius, Radius, 10.0f, DepthRange);
        return LightProj * LightView;
    }

    FMatrix ComputePointFaceViewProj(const FVector& LightPos, uint32 FaceIdx)
    {
        static const FVector FaceDirs[6] = {
            {  1.0f,  0.0f,  0.0f }, // +X
            { -1.0f,  0.0f,  0.0f }, // -X
            {  0.0f,  1.0f,  0.0f }, // +Y
            {  0.0f, -1.0f,  0.0f }, // -Y
            {  0.0f,  0.0f,  1.0f }, // +Z
            {  0.0f,  0.0f, -1.0f }  // -Z
        };
        static const FVector FaceUps[6] = {
            { 0.0f,  0.0f, 1.0f },
            { 0.0f,  0.0f, 1.0f },
            { 0.0f,  0.0f, 1.0f },
            { 0.0f,  0.0f, 1.0f },
            { 0.0f, -1.0f, 0.0f },
            { 0.0f,  1.0f, 0.0f }
        };
        const FMatrix View = FMatrix::LookAtLH(LightPos, LightPos + FaceDirs[FaceIdx], FaceUps[FaceIdx]);
        const FMatrix Proj = FMatrix::PerspectiveReversedZ(DegreesToRadians(90.0f), 1.0f, 8.0f);
        return Proj * View;
    }

    const char* const GPointLightPassNames[FCascadedShadowPass::MaxPointShadowLights] = {
        "Shadow_PointLight_0", "Shadow_PointLight_1", "Shadow_PointLight_2", "Shadow_PointLight_3",
        "Shadow_PointLight_4", "Shadow_PointLight_5", "Shadow_PointLight_6", "Shadow_PointLight_7"
    };

    const char* const GCascadePassNames[FCascadedShadowPass::CascadeCount] = {
        "Shadow_CSM_Cascade0", "Shadow_CSM_Cascade1", "Shadow_CSM_Cascade2", "Shadow_CSM_Cascade3"
    };
}

bool FShadowCullingContext::EnsureCapacity(
    FDynamicRHI& RHI,
    uint32 RequiredMeshlets,
    uint32 RequiredContexts,
    bool bMeshShaderPath)
{
    const uint32 SafeReq = std::max(64u, RequiredMeshlets);
    const uint32 SafeCtx = std::clamp(RequiredContexts, 1u, MaxTotalShadowViews);
    const uint32 Stride = bMeshShaderPath ? static_cast<uint32>(sizeof(uint32))
                                          : static_cast<uint32>(sizeof(FGPUDrawIndexedIndirectCommand));

    if (Capacity < SafeReq || ContextCount != SafeCtx || ElementStrideBytes != Stride ||
        !VisibleListOrArgsBuffer || !MaskedListOrArgsBuffer)
    {
        const uint32 NewCap = (Capacity < SafeReq) ? std::max(SafeReq, Capacity * 2u) : Capacity;
        const uint64 TotalBytes = static_cast<uint64>(SafeCtx) * static_cast<uint64>(NewCap) * static_cast<uint64>(Stride);
        VisibleListOrArgsBuffer = RHI.CreateBuffer(
            { TotalBytes, Stride,
              EBufferUsageFlags::StorageBuffer | EBufferUsageFlags::IndirectBuffer,
              FString("ShadowCull_VisListOrArgs_") + std::to_string(SafeCtx) + "ctx" });
        MaskedListOrArgsBuffer = RHI.CreateBuffer(
            { TotalBytes, Stride,
              EBufferUsageFlags::StorageBuffer | EBufferUsageFlags::IndirectBuffer,
              FString("ShadowCull_MaskedListOrArgs_") + std::to_string(SafeCtx) + "ctx" });
        Capacity = NewCap;
        ContextCount = SafeCtx;
        ElementStrideBytes = Stride;
    }

    if (!VisibleCountBuffer)
    {
        VisibleCountBuffer = RHI.CreateBuffer(
            { static_cast<uint64>(MaxTotalShadowViews) * sizeof(uint32), sizeof(uint32),
              EBufferUsageFlags::StorageBuffer | EBufferUsageFlags::IndirectBuffer | EBufferUsageFlags::TransferSrc,
              "ShadowCull_VisCounts" });
    }
    if (!MaskedCountBuffer)
    {
        MaskedCountBuffer = RHI.CreateBuffer(
            { static_cast<uint64>(MaxTotalShadowViews) * sizeof(uint32), sizeof(uint32),
              EBufferUsageFlags::StorageBuffer | EBufferUsageFlags::IndirectBuffer,
              "ShadowCull_MaskedCounts" });
    }

    if (!MeshTaskArgsBuffer)
    {
        MeshTaskArgsBuffer = RHI.CreateBuffer(
            { static_cast<uint64>(MaxTotalShadowViews) * sizeof(FShadowTaskArgsSlotGPU),
              sizeof(FShadowTaskArgsSlotGPU),
              EBufferUsageFlags::StorageBuffer | EBufferUsageFlags::IndirectBuffer,
              "ShadowCull_MeshTaskArgs" });
    }
    if (!MaskedMeshTaskArgsBuffer)
    {
        MaskedMeshTaskArgsBuffer = RHI.CreateBuffer(
            { static_cast<uint64>(MaxTotalShadowViews) * sizeof(FShadowTaskArgsSlotGPU),
              sizeof(FShadowTaskArgsSlotGPU),
              EBufferUsageFlags::StorageBuffer | EBufferUsageFlags::IndirectBuffer,
              "ShadowCull_MaskedMeshTaskArgs" });
    }

    for (uint32 i = 0; i < GMaxFramesInFlight; ++i)
    {
        if (!ViewUniformBuffers[i])
        {
            ViewUniformBuffers[i] = RHI.CreateBuffer(
                { MaxTotalShadowViews * sizeof(FShadowCullViewGPU),
                  sizeof(FShadowCullViewGPU),
                  EBufferUsageFlags::StorageBuffer | EBufferUsageFlags::CpuVisible,
                  FString("ShadowCull_Views_") + std::to_string(i) });
        }
        if (!ReadbackBuffers[i])
        {
            const uint32 ZeroRB[MaxTotalShadowViews]{};
            ReadbackBuffers[i] = RHI.CreateBuffer(
                { sizeof(ZeroRB), 4,
                  EBufferUsageFlags::TransferDst | EBufferUsageFlags::CpuVisible,
                  FString("ShadowCull_Readback_") + std::to_string(i) },
                ZeroRB);
            bReadbackReady[i] = false;
            ReadbackTotalClusters[i] = 0;
            ReadbackActiveViews[i] = 0;
            ReadbackPointLightCount[i] = 0;
            ReadbackContextCount[i] = 0;
            ReadbackContextMode[i] = EShadowCullingContextMode::SharedSequential;
        }
    }

    return VisibleListOrArgsBuffer && MaskedListOrArgsBuffer &&
           VisibleCountBuffer && MaskedCountBuffer &&
           MeshTaskArgsBuffer && MaskedMeshTaskArgsBuffer && ViewUniformBuffers[0];
}

uint64 FShadowCullingContext::GetBufferBytes() const
{
    uint64 Bytes = 2ull * static_cast<uint64>(ContextCount) * static_cast<uint64>(Capacity) * static_cast<uint64>(ElementStrideBytes);
    Bytes += 2ull * static_cast<uint64>(MaxTotalShadowViews) * sizeof(uint32);
    Bytes += 2ull * static_cast<uint64>(MaxTotalShadowViews) * sizeof(FShadowTaskArgsSlotGPU);
    Bytes += static_cast<uint64>(GMaxFramesInFlight) * MaxTotalShadowViews * (sizeof(FShadowCullViewGPU) + sizeof(uint32));
    return Bytes;
}

void FShadowCullingContext::Shutdown()
{
    MaskedMeshTaskArgsBuffer.reset();
    MaskedCountBuffer.reset();
    MaskedListOrArgsBuffer.reset();
    VisibleListOrArgsBuffer.reset();
    VisibleCountBuffer.reset();
    MeshTaskArgsBuffer.reset();
    for (uint32 i = 0; i < GMaxFramesInFlight; ++i)
    {
        ViewUniformBuffers[i].reset();
        ReadbackBuffers[i].reset();
        bReadbackReady[i] = false;
        ReadbackTotalClusters[i] = 0;
        ReadbackActiveViews[i] = 0;
        ReadbackPointLightCount[i] = 0;
        ReadbackContextCount[i] = 0;
        ReadbackContextMode[i] = EShadowCullingContextMode::SharedSequential;
    }
    Capacity = 0;
    ContextCount = 0;
}

void FCascadedShadowPass::ExtractNormalizedFrustumPlanes(const FMatrix& VP, UNICORN_FLOAT4 OutPlanes[6])
{
    auto GetRow = [&](int r) -> FVector4
    {
        // FMatrix is column-major (M[col][row])
        return FVector4(VP.M[0][r], VP.M[1][r], VP.M[2][r], VP.M[3][r]);
    };
    const FVector4 R0 = GetRow(0);
    const FVector4 R1 = GetRow(1);
    const FVector4 R2 = GetRow(2);
    const FVector4 R3 = GetRow(3);

    const FVector4 Raw[6] = {
        { R3.X + R0.X, R3.Y + R0.Y, R3.Z + R0.Z, R3.W + R0.W }, // Left
        { R3.X - R0.X, R3.Y - R0.Y, R3.Z - R0.Z, R3.W - R0.W }, // Right
        { R3.X + R1.X, R3.Y + R1.Y, R3.Z + R1.Z, R3.W + R1.W }, // Bottom
        { R3.X - R1.X, R3.Y - R1.Y, R3.Z - R1.Z, R3.W - R1.W }, // Top
        { R2.X,        R2.Y,        R2.Z,        R2.W        }, // Far (Reverse-Z: z >= 0)
        { R3.X - R2.X, R3.Y - R2.Y, R3.Z - R2.Z, R3.W - R2.W }  // Near (Reverse-Z: z <= w)
    };

    for (int i = 0; i < 6; ++i)
    {
        const float Len = std::sqrt(Raw[i].X * Raw[i].X + Raw[i].Y * Raw[i].Y + Raw[i].Z * Raw[i].Z);
        if (Len > 1e-6f)
        {
            const float Inv = 1.0f / Len;
            OutPlanes[i] = { Raw[i].X * Inv, Raw[i].Y * Inv, Raw[i].Z * Inv, Raw[i].W * Inv };
        }
        else
        {
            OutPlanes[i] = { 0.0f, 0.0f, 0.0f, 1.0f };
        }
    }
}

TArray<FPointShadowTileAlloc> FCascadedShadowPass::AllocatePointShadowAtlasTiles(
    const TArray<FPointLightData>& PointLights,
    const FVector& CameraPos,
    uint32 MaxLights)
{
    struct FCandidate
    {
        uint32 LightIdx = 0;
        float Score = 0.0f;
    };
    TArray<FCandidate> Cands;
    for (uint32 i = 0; i < static_cast<uint32>(PointLights.size()); ++i)
    {
        if (PointLights[i].bCastShadow && PointLights[i].Intensity > 0.0f)
        {
            const float Dist = std::max((PointLights[i].Position - CameraPos).Size(), 10.0f);
            Cands.push_back({ i, PointLights[i].Radius / Dist });
        }
    }
    std::stable_sort(Cands.begin(), Cands.end(),
        [](const FCandidate& A, const FCandidate& B) { return A.Score > B.Score; });
    if (Cands.size() > MaxLights)
    {
        Cands.resize(MaxLights);
    }

    constexpr uint32 GridDim = LocalAtlasResolution / LocalAtlasBaseCell; // 16x16
    bool Occupied[GridDim * GridDim]{};

    auto TryAllocBlock = [&](uint32 SpanCells, uint32& OutX, uint32& OutY) -> bool
    {
        for (uint32 y = 0; y + SpanCells <= GridDim; y += SpanCells)
        {
            for (uint32 x = 0; x + SpanCells <= GridDim; x += SpanCells)
            {
                bool bFree = true;
                for (uint32 dy = 0; dy < SpanCells && bFree; ++dy)
                {
                    for (uint32 dx = 0; dx < SpanCells; ++dx)
                    {
                        if (Occupied[(y + dy) * GridDim + (x + dx)]) { bFree = false; break; }
                    }
                }
                if (bFree)
                {
                    for (uint32 dy = 0; dy < SpanCells; ++dy)
                        for (uint32 dx = 0; dx < SpanCells; ++dx)
                            Occupied[(y + dy) * GridDim + (x + dx)] = true;
                    OutX = x * LocalAtlasBaseCell;
                    OutY = y * LocalAtlasBaseCell;
                    return true;
                }
            }
        }
        return false;
    };

    TArray<FPointShadowTileAlloc> Results;
    Results.reserve(Cands.size());
    for (const auto& Cand : Cands)
    {
        const uint32 DesiredSpan = (Cand.Score >= 0.45f) ? 4u : ((Cand.Score >= 0.18f) ? 2u : 1u);
        uint32 ChosenSpan = DesiredSpan;
        FPointShadowTileAlloc Alloc{};
        Alloc.LightIndex = Cand.LightIdx;
        Alloc.Slot = static_cast<uint32>(Results.size());

        bool bPlaced = false;
        while (ChosenSpan >= 1u && !bPlaced)
        {
            bool TempOcc[GridDim * GridDim];
            std::memcpy(TempOcc, Occupied, sizeof(Occupied));
            bool bAllSix = true;
            for (uint32 f = 0; f < 6u; ++f)
            {
                if (!TryAllocBlock(ChosenSpan, Alloc.FaceX[f], Alloc.FaceY[f]))
                {
                    bAllSix = false;
                    break;
                }
            }
            if (bAllSix)
            {
                bPlaced = true;
                Alloc.TileSizePx = ChosenSpan * LocalAtlasBaseCell;
            }
            else
            {
                std::memcpy(Occupied, TempOcc, sizeof(Occupied));
                ChosenSpan /= 2u;
            }
        }

        if (bPlaced)
        {
            Results.push_back(Alloc);
        }
    }
    return Results;
}

FCascadedShadowPass::FCascadedShadowPass()
{
    Desc.TypeName = "CascadedShadowPass";
    Desc.StageId = "ShadowMap";
    Desc.DisplayName = LOCTEXT("Pass_CSM", "阴影阶段: GPU-Driven CSM + 点光源阴影图集");
    Desc.Category = LOCTEXT("Cat_Shadow", "阴影");
    Desc.BriefDescription = LOCTEXT("Pass_CSM_Brief",
        "GPU-Driven 阴影剔除（6 平面视锥 + 点光源半径球剔除 + 间接绘制），支持共用单份上下文依次剔除或每 Pass 独立上下文并行剔除（空间换时间）。");
    Desc.Inputs = {
        { "GPUScene", LOCTEXT("Pin_GPUScene", "GPU 场景缓冲"), LOCTEXT("Pin_GPUScene_D", "全局实例/Meshlet/几何 SSBO"), EPassPinDirection::Input, EPassResourceKind::Buffer }
    };
    Desc.Outputs = {
        { "ShadowAtlas", LOCTEXT("Pin_ShadowAtlas", "CSM 阴影图集 (D32F)"), LOCTEXT("Pin_ShadowAtlas_D", "4096×4096 4 级联深度图集"), EPassPinDirection::Output, EPassResourceKind::Texture2D, EPixelFormat::D32_SFLOAT }
    };
    Desc.PrivateResources = {
        { "ShadowDataBuffers[2]", LOCTEXT("Res_CSMData", "双缓冲阴影矩阵缓冲"), EPassResourceKind::Buffer, "2×4288B SSBO", 0, 2 * sizeof(FCSMShadowDataGPU), true },
        { "SharedCullCtx",        LOCTEXT("Res_ShadowCullCtx", "阴影剔除上下文 (1份或N份)"), EPassResourceKind::Buffer, "VisList/Args/Views/Readback", 0, 256 * 1024, true }
    };
}

FPassMemoryFootprint FCascadedShadowPass::GetMemoryFootprint(const FIntPoint& /*ViewportSize*/) const
{
    FPassMemoryFootprint FP;
    FP.CpuPersistentBytes = 0;
    FP.GpuPersistentBytes = 2ull * sizeof(FCSMShadowDataGPU) + SharedCullCtx.GetBufferBytes();
    FP.GpuTransientEstBytes =
        static_cast<uint64>(AtlasResolution) * AtlasResolution * 4ull +
        static_cast<uint64>(LocalAtlasResolution) * LocalAtlasResolution * 4ull;
    return FP;
}

FShadowCullStats FCascadedShadowPass::GetLastCullStats() const
{
    std::lock_guard<std::mutex> Lock(CullStatsMutex);
    return LastCullStats;
}

bool FCascadedShadowPass::Initialize(FDynamicRHI& RHI)
{
    NearestClampSampler = RHI.CreateSampler({ ESamplerFilter::Nearest, ESamplerAddressMode::ClampToEdge, 1.0f });
    LinearWrapSampler   = RHI.CreateSampler({ ESamplerFilter::Linear,  ESamplerAddressMode::Repeat,      8.0f });

    auto& SCM = FShaderCompilerManager::Get();
    const auto VSOut = SCM.CompileShader({ "/Features/Shadows/CSMDepth.usf", "MainVS", EShaderFrequency::Vertex });
    const auto PSOut = SCM.CompileShader({ "/Features/Shadows/CSMDepth.usf", "MainPS", EShaderFrequency::Pixel });
    if (!VSOut.bSuccess || !PSOut.bSuccess)
    {
        return false;
    }

    auto VS = RHI.CreateShader(EShaderFrequency::Vertex, VSOut.SpirvBytes, "MainVS", "CSMDepth_VS");
    auto PS = RHI.CreateShader(EShaderFrequency::Pixel,  PSOut.SpirvBytes, "MainPS", "CSMDepth_PS");

    FRHIGraphicsPipelineDesc PDesc;
    PDesc.VertexShader = VS;
    PDesc.PixelShader = PS;
    PDesc.VertexLayout.Stride = sizeof(FStaticMeshVertex);
    PDesc.VertexLayout.Elements = {
        { 0, offsetof(FStaticMeshVertex, Position), EVertexElementType::Float3 },
        { 3, offsetof(FStaticMeshVertex, UV),       EVertexElementType::Float2 }
    };
    PDesc.ColorAttachmentFormats = {};
    PDesc.DepthAttachmentFormat = EPixelFormat::D32_SFLOAT;
    PDesc.CullMode = ECullMode::None;
    PDesc.bDepthTestEnable = true;
    PDesc.bDepthWriteEnable = true;
    PDesc.DepthCompareOp = ECompareOp::GreaterOrEqual;
    PDesc.DebugName = "CSMDepthOnlyPSO";
    DepthPSO = RHI.CreateGraphicsPipelineState(PDesc);

    for (uint32 i = 0; i < GMaxFramesInFlight; ++i)
    {
        ShadowDataBuffers[i] = RHI.CreateBuffer(
            { sizeof(FCSMShadowDataGPU), sizeof(FCSMShadowDataGPU),
              EBufferUsageFlags::StorageBuffer | EBufferUsageFlags::CpuVisible,
              FString("CSM_ShadowData_") + std::to_string(i) });
    }

    // GPU-Driven shadow culling & depth rasterization pipelines
    const auto CullOut      = SCM.CompileShader({ "/Features/Shadows/ShadowCull.usf", "ShadowCullCS",          EShaderFrequency::Compute });
    const auto TaskArgsOut  = SCM.CompileShader({ "/Features/Shadows/ShadowCull.usf", "ShadowBuildTaskArgsCS", EShaderFrequency::Compute });
    const auto IndVSOut     = SCM.CompileShader({ "/Features/Shadows/ShadowDepthGPUDriven.usf", "IndirectVS", EShaderFrequency::Vertex });
    const auto IndPSOut     = SCM.CompileShader({ "/Features/Shadows/ShadowDepthGPUDriven.usf", "DepthPS",    EShaderFrequency::Pixel });

    if (CullOut.bSuccess && TaskArgsOut.bSuccess)
    {
        CullPSO = RHI.CreateComputePipelineState(
            RHI.CreateShader(EShaderFrequency::Compute, CullOut.SpirvBytes, "ShadowCullCS", "Shadow_CullCS"),
            "Shadow_CullPSO");
        BuildTaskArgsPSO = RHI.CreateComputePipelineState(
            RHI.CreateShader(EShaderFrequency::Compute, TaskArgsOut.SpirvBytes, "ShadowBuildTaskArgsCS", "Shadow_BuildTaskArgsCS"),
            "Shadow_BuildTaskArgsPSO");
    }

    if (IndVSOut.bSuccess && IndPSOut.bSuccess)
    {
        FRHIGraphicsPipelineDesc IDesc;
        IDesc.VertexShader = RHI.CreateShader(EShaderFrequency::Vertex, IndVSOut.SpirvBytes, "IndirectVS", "Shadow_IndirectVS");
        IDesc.PixelShader  = RHI.CreateShader(EShaderFrequency::Pixel,  IndPSOut.SpirvBytes, "DepthPS",    "Shadow_DepthPS");
        IDesc.VertexLayout.Stride = sizeof(FStaticMeshVertex);
        IDesc.VertexLayout.Elements = {
            { 0, offsetof(FStaticMeshVertex, Position), EVertexElementType::Float3 },
            { 3, offsetof(FStaticMeshVertex, UV),       EVertexElementType::Float2 }
        };
        IDesc.ColorAttachmentFormats = {};
        IDesc.DepthAttachmentFormat = EPixelFormat::D32_SFLOAT;
        IDesc.CullMode = ECullMode::None;
        IDesc.bDepthTestEnable = true;
        IDesc.bDepthWriteEnable = true;
        IDesc.DepthCompareOp = ECompareOp::GreaterOrEqual;
        IDesc.DebugName = "Shadow_MaskedIndirectDepthPSO";
        IndirectDepthPSO = RHI.CreateGraphicsPipelineState(IDesc);

        // M38-3 (SHD-01): Opaque pure-depth PSO (no PixelShader, ECullMode::Back -> Early-Z + 2x depth raster rate)
        IDesc.PixelShader = nullptr;
        IDesc.CullMode = ECullMode::Back;
        IDesc.bFrontCounterClockwise = false;
        IDesc.DebugName = "Shadow_OpaqueIndirectDepthPSO";
        OpaqueIndirectDepthPSO = RHI.CreateGraphicsPipelineState(IDesc);
    }

    bUseMeshShaderPath = false;
    if (RHI.GetCapabilities().bMeshShader && !FGPUDrivenVisibilityPass::GForceDisableMeshShader &&
        BuildTaskArgsPSO && IndPSOut.bSuccess)
    {
        const auto MeshASOut = SCM.CompileShader({ "/Features/Shadows/ShadowDepthGPUDriven.usf", "MainAS", EShaderFrequency::Task });
        const auto MeshMSOut = SCM.CompileShader({ "/Features/Shadows/ShadowDepthGPUDriven.usf", "MainMS", EShaderFrequency::Mesh });
        if (MeshASOut.bSuccess && MeshMSOut.bSuccess)
        {
            FRHIGraphicsPipelineDesc MDesc;
            MDesc.TaskShader  = RHI.CreateShader(EShaderFrequency::Task,  MeshASOut.SpirvBytes, "MainAS",  "Shadow_MeshAS");
            MDesc.MeshShader  = RHI.CreateShader(EShaderFrequency::Mesh,  MeshMSOut.SpirvBytes, "MainMS",  "Shadow_MeshMS");
            MDesc.PixelShader = RHI.CreateShader(EShaderFrequency::Pixel, IndPSOut.SpirvBytes,  "DepthPS", "Shadow_MeshDepthPS");
            MDesc.ColorAttachmentFormats = {};
            MDesc.DepthAttachmentFormat = EPixelFormat::D32_SFLOAT;
            MDesc.CullMode = ECullMode::None;
            MDesc.bDepthTestEnable = true;
            MDesc.bDepthWriteEnable = true;
            MDesc.DepthCompareOp = ECompareOp::GreaterOrEqual;
            MDesc.DebugName = "Shadow_MaskedMeshDepthPSO";
            MeshDepthPSO = RHI.CreateGraphicsPipelineState(MDesc);

            // M38-3 (SHD-01): Opaque pure-depth Mesh Shader PSO (no PixelShader, ECullMode::Back)
            MDesc.PixelShader = nullptr;
            MDesc.CullMode = ECullMode::Back;
            MDesc.bFrontCounterClockwise = false;
            MDesc.DebugName = "Shadow_OpaqueMeshDepthPSO";
            OpaqueMeshDepthPSO = RHI.CreateGraphicsPipelineState(MDesc);
            if (MeshDepthPSO && OpaqueMeshDepthPSO)
            {
                bUseMeshShaderPath = true;
            }
        }
    }

    SharedCullCtx.EnsureCapacity(RHI, 64u, 1u, bUseMeshShaderPath);

    UNICORN_LOG(LogRDG, Display, "阴影阶段 GPU-Driven 初始化完成: 路径=%s (CullPSO=%d, IndirectPSO=%d, MeshPSO=%d)",
        bUseMeshShaderPath ? "VK_EXT_mesh_shader (Task+Mesh)" : "DrawIndexedIndirectCount",
        CullPSO ? 1 : 0, IndirectDepthPSO ? 1 : 0, MeshDepthPSO ? 1 : 0);

    return DepthPSO && NearestClampSampler && LinearWrapSampler && ShadowDataBuffers[0];
}

void FCascadedShadowPass::Shutdown()
{
    SharedCullCtx.Shutdown();
    for (uint32 i = 0; i < GMaxFramesInFlight; ++i)
    {
        ShadowDataBuffers[i].reset();
    }
    OpaqueMeshDepthPSO.reset();
    MeshDepthPSO.reset();
    OpaqueIndirectDepthPSO.reset();
    IndirectDepthPSO.reset();
    BuildTaskArgsPSO.reset();
    CullPSO.reset();
    DepthPSO.reset();
    NearestClampSampler.reset();
    LinearWrapSampler.reset();
}

FCascadedShadowData FCascadedShadowPass::AddToRDG(
    FRDGBuilder& Builder,
    const FScene& Scene,
    const FSceneView& View,
    uint64 FrameIndex,
    const TArray<FSkinnedShadowDrawItem>* SkinnedShadowItems,
    const FGPUScene* GPUScene,
    const FVirtualShadowMapPass* OptionalVSM)
{
    const uint32 Slot = static_cast<uint32>(FrameIndex % GMaxFramesInFlight);
    FrameSlot = Slot;
    FRHIBufferRef ActiveShadowBuf = ShadowDataBuffers[Slot];

    FCascadedShadowData Out;
    Out.PointLightShadowSlots.assign(Scene.PointLights.size(), -1);

    const bool bDirShadow = Scene.DirectionalLight.bEnabled &&
                            Scene.DirectionalLight.bCastShadow &&
                            Scene.DirectionalLight.Intensity > 1e-4f;
    const TArray<FPointShadowTileAlloc> TileAllocs =
        AllocatePointShadowAtlasTiles(Scene.PointLights, View.CameraPosition, MaxPointShadowLights);
    const uint32 LocalShadowCount = static_cast<uint32>(TileAllocs.size());

    const bool bHasVSM = (OptionalVSM != nullptr) && OptionalVSM->IsFrameVSMValid() &&
                         (OptionalVSM->GetVirtualPageTableBuffer() != nullptr) &&
                         (OptionalVSM->GetPhysicalDepthPoolBuffer() != nullptr);
    const bool bHasContactMask = (OptionalVSM != nullptr) && OptionalVSM->GetFrameContactShadowMaskRDG().IsValid();
    if (bHasVSM)
    {
        Out.VSMPageTable    = OptionalVSM->GetFramePageTableRDG();
        Out.VSMPhysicalPool = OptionalVSM->GetFramePhysicalPoolRDG();
    }
    if (bHasContactMask)
    {
        Out.ContactShadowMask = OptionalVSM->GetFrameContactShadowMaskRDG();
    }

    // Early-out when the scene has NO shadow-casting directional or local point lights (e.g. Cornell Box):
    // skip creating the 64 MB CSM_ShadowAtlas and skip the Shadow_CSM_Clear pass completely.
    if (!bDirShadow && LocalShadowCount == 0 && !bHasVSM && !bHasContactMask)
    {
        std::lock_guard<std::mutex> Lock(CullStatsMutex);
        LastCullStats = FShadowCullStats{};
        return Out;
    }

    FRDGTextureHandle AtlasHandle = Builder.CreateTexture("CSM_ShadowAtlas",
        { AtlasResolution, AtlasResolution, 1, 1, EPixelFormat::D32_SFLOAT,
          ETextureUsageFlags::DepthStencil | ETextureUsageFlags::Sampled });
    Out.ShadowAtlas = AtlasHandle;
    Out.ShadowDataBuffer = ActiveShadowBuf;

    float SceneScale = 1.0f;
    float SceneRadius = 2000.0f;
    if (Scene.SceneBounds.bIsValid)
    {
        SceneRadius = std::max(100.0f, (Scene.SceneBounds.Max - Scene.SceneBounds.Min).Size() * 0.5f);
        SceneScale = std::clamp(SceneRadius / 4000.0f, 1.0f, 24.0f);
    }
    const float MaxCascadeFar = std::max(10000.0f * SceneScale, std::min(View.FarZ, SceneRadius * 2.2f));
    const float Splits[4] = {
        550.0f * SceneScale,
        1500.0f * SceneScale,
        std::max(3800.0f * SceneScale, MaxCascadeFar * 0.42f),
        MaxCascadeFar
    };
    const float BackOffset = std::max(3000.0f * SceneScale, SceneRadius);
    FMatrix CascadeVPs[4];
    FVector CascadeEyes[4]{};
    float CascadeTexelWorld[4]{ 1.0f, 2.0f, 4.0f, 8.0f };
    float CascadeDepthRange[4]{ 6000.0f, 8000.0f, 12000.0f, 24000.0f };
    const uint32 QuadrantRes = AtlasResolution / 2u;
    if (bDirShadow)
    {
        float PrevSplit = View.NearZ;
        for (uint32 c = 0; c < CascadeCount; ++c)
        {
            CascadeVPs[c] = ComputeCascadeViewProj(
                View, Scene.DirectionalLight.Direction, PrevSplit, Splits[c], QuadrantRes, BackOffset,
                CascadeTexelWorld[c], CascadeDepthRange[c], CascadeEyes[c]);
            PrevSplit = Splits[c];
        }
    }
    const FVector SunToLight = (-Scene.DirectionalLight.Direction).GetSafeNormal();

    TArray<FMatrix> LocalFaceVPs;
    LocalFaceVPs.reserve(static_cast<size_t>(LocalShadowCount) * 6u);
    for (const auto& Alloc : TileAllocs)
    {
        Out.PointLightShadowSlots[Alloc.LightIndex] = static_cast<int32>(Alloc.Slot);
        const FVector LightPos = Scene.PointLights[Alloc.LightIndex].Position;
        for (uint32 f = 0; f < 6u; ++f)
        {
            LocalFaceVPs.push_back(ComputePointFaceViewProj(LightPos, f));
        }
    }

    if (LocalShadowCount > 0)
    {
        Out.LocalShadowAtlas = Builder.CreateTexture("Local_ShadowAtlas",
            { LocalAtlasResolution, LocalAtlasResolution, 1, 1, EPixelFormat::D32_SFLOAT,
              ETextureUsageFlags::DepthStencil | ETextureUsageFlags::Sampled });
    }
    FRDGTextureHandle LocalAtlasHandle = Out.LocalShadowAtlas;

    // Build shadow view descriptors (index 0..3 = CSM, 4 + l*6 + f = point lights)
    const uint32 ActiveViewCount = CascadeCount + LocalShadowCount * 6u;
    const uint32 FirstCullView = bDirShadow ? 0u : CascadeCount;
    const uint32 NumCullViews = (ActiveViewCount > FirstCullView) ? (ActiveViewCount - FirstCullView) : 0u;
    const bool bHasAnyShadowPass = (NumCullViews > 0u);

    TArray<FShadowCullViewGPU> CullViews(ActiveViewCount);
    for (uint32 c = 0; c < CascadeCount; ++c)
    {
        auto& V = CullViews[c];
        if (bDirShadow)
        {
            V.ViewProj.StoreFrom(CascadeVPs[c]);
            ExtractNormalizedFrustumPlanes(CascadeVPs[c], V.FrustumPlanes);
        }
        const FVector LightRayDir = Scene.DirectionalLight.Direction.GetSafeNormal();
        V.SphereCullCenterRadius = { 0.0f, 0.0f, 0.0f, 0.0f };
        V.ViewOriginAndFlags = { LightRayDir.X, LightRayDir.Y, LightRayDir.Z, 0.0f };
    }
    for (uint32 l = 0; l < LocalShadowCount; ++l)
    {
        const auto& L = Scene.PointLights[TileAllocs[l].LightIndex];
        for (uint32 f = 0; f < 6u; ++f)
        {
            const uint32 FlatIdx = l * 6u + f;
            auto& V = CullViews[CascadeCount + FlatIdx];
            V.ViewProj.StoreFrom(LocalFaceVPs[FlatIdx]);
            ExtractNormalizedFrustumPlanes(LocalFaceVPs[FlatIdx], V.FrustumPlanes);
            V.SphereCullCenterRadius = { L.Position.X, L.Position.Y, L.Position.Z, L.Radius };
            V.ViewOriginAndFlags = { L.Position.X, L.Position.Y, L.Position.Z, 1.0f };
        }
    }

    const bool bUseMeshNow = bUseMeshShaderPath && MeshDepthPSO && BuildTaskArgsPSO &&
                             GPUScene && GPUScene->MeshletUniqueVerticesBuffer && GPUScene->MeshletLocalTrianglesBuffer;
    const bool bRunGPUDriven = bUseGPUDriven && GDynamicRHI && GPUScene && GPUScene->IsValid() && CullPSO &&
                               (bUseMeshNow || IndirectDepthPSO != nullptr);
    const bool bParallelMode = bRunGPUDriven && bHasAnyShadowPass &&
                               (CullingContextMode == EShadowCullingContextMode::PerPassParallel);
    const uint32 RequiredContexts = bParallelMode ? std::max(1u, ActiveViewCount) : 1u;
    const uint32 MeshletInstCount = bRunGPUDriven ? GPUScene->GetTotalMeshletInstances() : 0u;
    if (bRunGPUDriven)
    {
        SharedCullCtx.EnsureCapacity(*GDynamicRHI, MeshletInstCount, RequiredContexts, bUseMeshNow);
    }
    const uint32 SlotCap = SharedCullCtx.Capacity;
    const uint64 CullCtxBytes = SharedCullCtx.GetBufferBytes();
    const EShadowCullingContextMode ActiveMode = CullingContextMode;

    // Register shared buffers as explicit RDG resources for exact ordering & Sync2 barriers
    const ERHIAccess PostCullListAccess = bUseMeshNow ? ERHIAccess::SRVGraphics : ERHIAccess::IndirectArgs;
    const ERHIAccess PostCullCntAccess  = bUseMeshNow ? ERHIAccess::SRVGraphics : ERHIAccess::IndirectArgs;

    FRDGBufferHandle ShadowDataH = Builder.RegisterExternalBuffer("Shadow_DataBuffer", ActiveShadowBuf, ERHIAccess::CopyDst);
    FRDGBufferHandle SharedVisListH{};
    FRDGBufferHandle SharedVisCntH{};
    FRDGBufferHandle SharedTaskArgsH{};
    FRDGBufferHandle SharedMaskedListH{};
    FRDGBufferHandle SharedMaskedCntH{};
    FRDGBufferHandle SharedMaskedTaskArgsH{};
    FRDGBufferHandle CullViewsH{};
    FRHIBufferRef ActiveCullViewsBuf = SharedCullCtx.ViewUniformBuffers[Slot];
    FRHIBufferRef ActiveReadbackBuf  = SharedCullCtx.ReadbackBuffers[Slot];
    if (bRunGPUDriven)
    {
        SharedVisListH        = Builder.RegisterExternalBuffer("ShadowCull_VisListOrArgs",    SharedCullCtx.VisibleListOrArgsBuffer,    PostCullListAccess);
        SharedVisCntH         = Builder.RegisterExternalBuffer("ShadowCull_VisCounts",        SharedCullCtx.VisibleCountBuffer,         PostCullCntAccess);
        SharedTaskArgsH       = Builder.RegisterExternalBuffer("ShadowCull_MeshTaskArgs",     SharedCullCtx.MeshTaskArgsBuffer,         ERHIAccess::IndirectArgs);
        SharedMaskedListH     = Builder.RegisterExternalBuffer("ShadowCull_MaskedListOrArgs", SharedCullCtx.MaskedListOrArgsBuffer,     PostCullListAccess);
        SharedMaskedCntH      = Builder.RegisterExternalBuffer("ShadowCull_MaskedCounts",     SharedCullCtx.MaskedCountBuffer,          PostCullCntAccess);
        SharedMaskedTaskArgsH = Builder.RegisterExternalBuffer("ShadowCull_MaskedTaskArgs",   SharedCullCtx.MaskedMeshTaskArgsBuffer,   ERHIAccess::IndirectArgs);
        CullViewsH            = Builder.RegisterExternalBuffer("ShadowCull_Views",            ActiveCullViewsBuf,                       ERHIAccess::CopyDst);
    }

    TArray<FSkinnedShadowDrawItem> SkinnedCopy;
    if (SkinnedShadowItems)
    {
        SkinnedCopy = *SkinnedShadowItems;
    }

    const FMatrix VSMLightVPForUpload = bHasVSM ? OptionalVSM->GetFrameLightViewProj() : FMatrix::Identity();
    const float VSMHalfExtentForUpload = bHasVSM ? OptionalVSM->GetFrameHalfExtentCm() : 0.0f;
    const uint32 VSMPageTableIdxForUpload = bHasVSM ? OptionalVSM->GetVirtualPageTableBuffer()->GetBindlessIndex() : UINT32_MAX;
    const uint32 VSMPhysPoolIdxForUpload = bHasVSM ? OptionalVSM->GetPhysicalDepthPoolBuffer()->GetBindlessIndex() : UINT32_MAX;
    const FRDGTextureHandle ContactMaskForUpload = Out.ContactShadowMask;

    // Shared upload + zero-stall readback lambda executed exactly once at the first shadow pass
    auto UploadFrameShadowData = [this, ActiveShadowBuf, ActiveCullViewsBuf, ActiveReadbackBuf, Slot,
                                  AtlasHandle, LocalAtlasHandle, CascadeVPs, Splits, CascadeTexelWorld, CascadeDepthRange,
                                  SunToLight, bDirShadow, LocalShadowCount, TileAllocs, LocalFaceVPs,
                                  bHasVSM, bHasContactMask, VSMLightVPForUpload, VSMHalfExtentForUpload,
                                  VSMPageTableIdxForUpload, VSMPhysPoolIdxForUpload, ContactMaskForUpload,
                                  CullViews = std::move(CullViews), bRunGPUDriven, bUseMeshNow, MeshletInstCount,
                                  ActiveViewCount, RequiredContexts, CullCtxBytes, ActiveMode]
                                  (FRDGPassExecuteContext& Ctx)
    {
        if (bRunGPUDriven && ActiveReadbackBuf)
        {
            Ctx.RHICmdList.ExecuteCustomNative([this, Slot, ActiveReadbackBuf, MeshletInstCount, ActiveViewCount,
                                                LocalShadowCount, RequiredContexts, CullCtxBytes, ActiveMode, bUseMeshNow](void*)
            {
                if (SharedCullCtx.bReadbackReady[Slot] && ActiveReadbackBuf->GetMappedData())
                {
                    const uint32* Data = static_cast<const uint32*>(ActiveReadbackBuf->GetMappedData());
                    FShadowCullStats Stats{};
                    Stats.bValid = (SharedCullCtx.ReadbackTotalClusters[Slot] > 0);
                    Stats.bGPUDriven = true;
                    Stats.bMeshShader = bUseMeshNow;
                    Stats.ContextMode = SharedCullCtx.ReadbackContextMode[Slot];
                    Stats.ContextCount = SharedCullCtx.ReadbackContextCount[Slot];
                    Stats.CullContextBytes = CullCtxBytes;
                    Stats.TotalClusters = SharedCullCtx.ReadbackTotalClusters[Slot];
                    Stats.ActiveViews = SharedCullCtx.ReadbackActiveViews[Slot];
                    Stats.PointLightCount = std::min(SharedCullCtx.ReadbackPointLightCount[Slot], MaxPointShadowLights);
                    for (uint32 c = 0; c < CascadeCount; ++c)
                    {
                        Stats.CascadeVisible[c] = Data[c];
                    }
                    for (uint32 l = 0; l < Stats.PointLightCount; ++l)
                    {
                        uint32 Sum = 0;
                        for (uint32 f = 0; f < 6u; ++f)
                        {
                            Sum += Data[CascadeCount + l * 6u + f];
                        }
                        Stats.PointLightVisible[l] = Sum;
                    }
                    std::lock_guard<std::mutex> Lock(CullStatsMutex);
                    LastCullStats = Stats;
                }
                SharedCullCtx.ReadbackTotalClusters[Slot] = MeshletInstCount;
                SharedCullCtx.ReadbackActiveViews[Slot] = ActiveViewCount;
                SharedCullCtx.ReadbackPointLightCount[Slot] = LocalShadowCount;
                SharedCullCtx.ReadbackContextCount[Slot] = RequiredContexts;
                SharedCullCtx.ReadbackContextMode[Slot] = ActiveMode;
                SharedCullCtx.bReadbackReady[Slot] = true;
            });
        }
        else if (!bRunGPUDriven)
        {
            std::lock_guard<std::mutex> Lock(CullStatsMutex);
            LastCullStats = {};
        }

        auto AtlasTex = Ctx.GetTexture(AtlasHandle);
        auto LocalTex = LocalAtlasHandle.IsValid() ? Ctx.GetTexture(LocalAtlasHandle) : nullptr;

        FCSMShadowDataGPU GPUData{};
        auto& H = GPUData.Header;
        for (uint32 c = 0; c < CascadeCount; ++c)
        {
            if (bDirShadow)
            {
                H.CascadeViewProj[c].StoreFrom(CascadeVPs[c]);
            }
        }
        H.CascadeSplits          = { Splits[0], Splits[1], Splits[2], Splits[3] };
        H.CascadeTexelWorld      = { CascadeTexelWorld[0], CascadeTexelWorld[1], CascadeTexelWorld[2], CascadeTexelWorld[3] };
        H.CascadeDepthRange      = { CascadeDepthRange[0], CascadeDepthRange[1], CascadeDepthRange[2], CascadeDepthRange[3] };
        H.SunDirToLight          = { SunToLight.X, SunToLight.Y, SunToLight.Z };
        H.Pad0                   = 0.0f;
        H.ShadowAtlasTexIdx      = AtlasTex ? AtlasTex->GetBindlessIndex() : UINT32_MAX;
        H.ShadowSamplerIdx       = NearestClampSampler->GetBindlessIndex();
        H.AtlasResolution        = static_cast<float>(AtlasResolution);
        H.NormalBiasCm           = 1.5f;
        H.bDirectionalCastShadow = bDirShadow ? 1u : 0u;
        H.LocalShadowAtlasTexIdx = LocalTex ? LocalTex->GetBindlessIndex() : UINT32_MAX;
        H.LocalShadowCount       = LocalShadowCount;
        H.LocalAtlasResolution   = static_cast<float>(LocalAtlasResolution);
        H.VSMLightViewProj.StoreFrom(VSMLightVPForUpload);
        H.VSMPageTableBufIdx      = bHasVSM ? VSMPageTableIdxForUpload : UINT32_MAX;
        H.VSMPhysicalPoolBufIdx   = bHasVSM ? VSMPhysPoolIdxForUpload : UINT32_MAX;
        auto ContactTex           = (bHasContactMask && ContactMaskForUpload.IsValid()) ? Ctx.GetTexture(ContactMaskForUpload) : nullptr;
        H.ContactShadowMaskTexIdx = ContactTex ? ContactTex->GetBindlessIndex() : UINT32_MAX;
        H.VSMVirtualPageDim       = FVirtualShadowMapPass::VirtualPageDim;
        H.VSMPhysicalPoolPagesX   = FVirtualShadowMapPass::PhysicalPoolDimPx / 128u;
        H.VSMPageTexelSize        = 128u;
        H.VSMHalfExtentCm         = VSMHalfExtentForUpload;
        H.VSMFlags                = (bHasVSM ? 1u : 0u) | (ContactTex ? 2u : 0u);

        const float InvLocalRes = 1.0f / static_cast<float>(LocalAtlasResolution);
        for (uint32 l = 0; l < LocalShadowCount && l < MaxPointShadowLights; ++l)
        {
            const auto& Alloc = TileAllocs[l];
            for (uint32 f = 0; f < 6u; ++f)
            {
                const uint32 FlatIdx = l * 6u + f;
                if (FlatIdx < LocalFaceVPs.size() && FlatIdx < 48u)
                {
                    GPUData.PointFaces[FlatIdx].FaceViewProj.StoreFrom(LocalFaceVPs[FlatIdx]);
                    GPUData.PointFaces[FlatIdx].AtlasRect = {
                        static_cast<float>(Alloc.FaceX[f]) * InvLocalRes,
                        static_cast<float>(Alloc.FaceY[f]) * InvLocalRes,
                        static_cast<float>(Alloc.TileSizePx) * InvLocalRes,
                        static_cast<float>(Alloc.TileSizePx)
                    };
                }
            }
        }

        if (ActiveShadowBuf)
        {
            Ctx.RHICmdList.UpdateBuffer(ActiveShadowBuf, &GPUData, sizeof(GPUData));
        }
        if (bRunGPUDriven && ActiveCullViewsBuf && !CullViews.empty())
        {
            Ctx.RHICmdList.UpdateBuffer(ActiveCullViewsBuf, CullViews.data(), CullViews.size() * sizeof(FShadowCullViewGPU));
        }
    };

    auto DrawShadowProxyFallback = [this](FRHICommandList& Cmd, const FMatrix& ViewProj, const FPrimitiveSceneProxy* Proxy, bool bOrthoCascade)
    {
        if (!Proxy || !Proxy->bVisible || !Proxy->bCastShadow ||
            !Proxy->Mesh || !Proxy->Mesh->VertexBuffer || !Proxy->Mesh->IndexBuffer)
        {
            return;
        }
        const auto& LOD0 = Proxy->Mesh->RenderData.LODs[0];
        const auto& Mats = Proxy->Mesh->RenderData.Materials;
        const FMatrix LightMVP = ViewProj * Proxy->LocalToWorld;
        const uint32 WrapSampIdx = LinearWrapSampler ? LinearWrapSampler->GetBindlessIndex() : 0u;
        const uint32 OrthoFlag = bOrthoCascade ? 2u : 0u;

        bool bHasMaskedOrTranslucent = false;
        for (const auto& M : Mats)
        {
            if (M.bAlphaMasked || M.IsTranslucent()) { bHasMaskedOrTranslucent = true; break; }
        }

        Cmd.BindVertexBuffer(Proxy->Mesh->VertexBuffer, 0);
        Cmd.BindIndexBuffer(Proxy->Mesh->IndexBuffer, 0, true);

        if (!bHasMaskedOrTranslucent || LOD0.Sections.empty())
        {
            FCSMDepthPC PC{};
            std::memcpy(PC.LightMVP, LightMVP.Data(), sizeof(PC.LightMVP));
            PC.AlbedoTexIdx = 0xFFFFu;
            PC.SamplerIdx   = WrapSampIdx;
            PC.AlphaCutoff  = 0.5f;
            PC.Flags        = OrthoFlag;
            Cmd.SetPushConstants(&PC, sizeof(PC));
            Cmd.DrawIndexed(static_cast<uint32>(LOD0.Indices.size()), 1, 0);
            return;
        }

        for (const auto& Sec : LOD0.Sections)
        {
            if (Sec.IndexCount == 0) continue;
            if (Sec.MaterialIndex < Mats.size() && Mats[Sec.MaterialIndex].IsTranslucent())
            {
                continue;
            }
            FCSMDepthPC PC{};
            std::memcpy(PC.LightMVP, LightMVP.Data(), sizeof(PC.LightMVP));
            PC.SamplerIdx = WrapSampIdx;
            PC.Flags      = OrthoFlag;
            if (Sec.MaterialIndex < Mats.size() && Mats[Sec.MaterialIndex].bAlphaMasked)
            {
                uint32 AlbedoIdx = 0xFFFFu;
                if (Sec.MaterialIndex < Proxy->Mesh->MaterialAlbedoTextures.size() &&
                    Proxy->Mesh->MaterialAlbedoTextures[Sec.MaterialIndex])
                {
                    AlbedoIdx = Proxy->Mesh->MaterialAlbedoTextures[Sec.MaterialIndex]->GetBindlessIndex();
                }
                PC.AlbedoTexIdx = AlbedoIdx;
                PC.AlphaCutoff  = Mats[Sec.MaterialIndex].AlphaCutoff;
                PC.Flags        = OrthoFlag | ((AlbedoIdx != 0xFFFFu) ? 1u : 0u);
            }
            Cmd.SetPushConstants(&PC, sizeof(PC));
            Cmd.DrawIndexed(Sec.IndexCount, 1, Sec.FirstIndex);
        }
    };

    auto DrawSkinnedShadowItems = [this](FRHICommandList& Cmd, const FMatrix& ViewProj, const TArray<FSkinnedShadowDrawItem>& Items, bool bOrthoCascade)
    {
        if (Items.empty() || !DepthPSO) return;
        const uint32 OrthoFlag = bOrthoCascade ? 2u : 0u;
        Cmd.SetGraphicsPipeline(DepthPSO);
        for (const auto& Sk : Items)
        {
            if (!Sk.VertexBuffer || !Sk.IndexBuffer || Sk.IndexCount == 0) continue;
            Cmd.BindVertexBuffer(Sk.VertexBuffer, Sk.VertexBufferOffset);
            Cmd.BindIndexBuffer(Sk.IndexBuffer, 0, true);
            const FMatrix LightMVP = ViewProj * Sk.LocalToWorld;
            FCSMDepthPC PC{};
            std::memcpy(PC.LightMVP, LightMVP.Data(), sizeof(PC.LightMVP));
            PC.AlbedoTexIdx = Sk.AlbedoTexIdx;
            PC.SamplerIdx   = LinearWrapSampler ? LinearWrapSampler->GetBindlessIndex() : 0u;
            PC.AlphaCutoff  = Sk.AlphaCutoff;
            PC.Flags        = OrthoFlag | ((Sk.bAlphaMasked && Sk.AlbedoTexIdx != 0xFFFFu) ? 1u : 0u);
            Cmd.SetPushConstants(&PC, sizeof(PC));
            Cmd.DrawIndexed(Sk.IndexCount, 1u, Sk.FirstIndex);
        }
    };

    // Draw helper for an already-culled view (M38-3: opaque pure-depth first, then masked/double-sided)
    auto RecordDrawCulledView = [this, GPUScene, ActiveCullViewsBuf, bUseMeshNow, MeshletInstCount, SlotCap]
                                (FRHICommandList& Cmd, uint32 ViewIdx, uint32 ContextIdx,
                                 uint32 VX, uint32 VY, uint32 VW, uint32 VH)
    {
        auto VisBuf        = SharedCullCtx.VisibleListOrArgsBuffer;
        auto CntBuf        = SharedCullCtx.VisibleCountBuffer;
        auto TaskBuf       = SharedCullCtx.MeshTaskArgsBuffer;
        auto MaskedVisBuf  = SharedCullCtx.MaskedListOrArgsBuffer;
        auto MaskedCntBuf  = SharedCullCtx.MaskedCountBuffer;
        auto MaskedTaskBuf = SharedCullCtx.MaskedMeshTaskArgsBuffer;

        Cmd.SetViewport(static_cast<float>(VX), static_cast<float>(VY), static_cast<float>(VW), static_cast<float>(VH));
        Cmd.SetScissor(static_cast<int32>(VX), static_cast<int32>(VY), VW, VH);

        if (bUseMeshNow)
        {
            FShadowDrawPC DrawPC{};
            DrawPC.ShadowViewsBufIdx        = ActiveCullViewsBuf->GetBindlessIndex();
            DrawPC.ViewIndex                = ViewIdx;
            DrawPC.InstanceBufferIdx        = GPUScene->InstanceBuffer->GetBindlessIndex();
            DrawPC.MeshletBufferIdx         = GPUScene->MeshletBuffer->GetBindlessIndex();
            DrawPC.MeshletInstanceBufferIdx = GPUScene->MeshletInstanceBuffer->GetBindlessIndex();
            DrawPC.MaterialBufferIdx        = GPUScene->MaterialBuffer->GetBindlessIndex();
            DrawPC.LinearSamplerIdx         = LinearWrapSampler->GetBindlessIndex();
            DrawPC.VertexPoolIdx            = GPUScene->VertexPoolBuffer->GetBindlessIndex();
            DrawPC.UniqueVertBufIdx         = GPUScene->MeshletUniqueVerticesBuffer->GetBindlessIndex();
            DrawPC.LocalTriBufIdx           = GPUScene->MeshletLocalTrianglesBuffer->GetBindlessIndex();
            DrawPC.VisibleListBaseElem      = ContextIdx * SlotCap;
            DrawPC.VisibleCountElemIdx      = ContextIdx;

            // 1. Opaque pure-depth pass (no PixelShader, ECullMode::Back)
            DrawPC.VisibleListIdx  = VisBuf->GetBindlessIndex();
            DrawPC.VisibleCountIdx = CntBuf->GetBindlessIndex();
            Cmd.SetGraphicsPipeline(OpaqueMeshDepthPSO ? OpaqueMeshDepthPSO : MeshDepthPSO);
            Cmd.SetPushConstants(&DrawPC, sizeof(DrawPC));
            Cmd.DrawMeshTasksIndirect(
                TaskBuf,
                static_cast<uint64>(ContextIdx) * sizeof(FShadowTaskArgsSlotGPU),
                1u,
                sizeof(FShadowTaskArgsSlotGPU));

            // 2. Alpha-masked / double-sided pass (DepthPS discard, ECullMode::None)
            DrawPC.VisibleListIdx  = MaskedVisBuf->GetBindlessIndex();
            DrawPC.VisibleCountIdx = MaskedCntBuf->GetBindlessIndex();
            Cmd.SetGraphicsPipeline(MeshDepthPSO);
            Cmd.SetPushConstants(&DrawPC, sizeof(DrawPC));
            Cmd.DrawMeshTasksIndirect(
                MaskedTaskBuf,
                static_cast<uint64>(ContextIdx) * sizeof(FShadowTaskArgsSlotGPU),
                1u,
                sizeof(FShadowTaskArgsSlotGPU));
        }
        else
        {
            FShadowDrawPC DrawPC{};
            DrawPC.ShadowViewsBufIdx        = ActiveCullViewsBuf->GetBindlessIndex();
            DrawPC.ViewIndex                = ViewIdx;
            DrawPC.InstanceBufferIdx        = GPUScene->InstanceBuffer->GetBindlessIndex();
            DrawPC.MeshletBufferIdx         = GPUScene->MeshletBuffer->GetBindlessIndex();
            DrawPC.MeshletInstanceBufferIdx = GPUScene->MeshletInstanceBuffer->GetBindlessIndex();
            DrawPC.MaterialBufferIdx        = GPUScene->MaterialBuffer->GetBindlessIndex();
            DrawPC.LinearSamplerIdx         = LinearWrapSampler->GetBindlessIndex();
            DrawPC.VertexPoolIdx            = GPUScene->VertexPoolBuffer->GetBindlessIndex();
            DrawPC.VisibleListBaseElem      = ContextIdx * SlotCap;
            DrawPC.VisibleCountElemIdx      = ContextIdx;
            Cmd.BindVertexBuffer(GPUScene->VertexPoolBuffer, 0);
            Cmd.BindIndexBuffer(GPUScene->IndexPoolBuffer, 0, true);
            const uint64 ArgByteOff = static_cast<uint64>(ContextIdx) * static_cast<uint64>(SlotCap) * sizeof(FGPUDrawIndexedIndirectCommand);
            const uint64 CntByteOff = static_cast<uint64>(ContextIdx) * sizeof(uint32);

            // 1. Opaque pure-depth pass
            Cmd.SetGraphicsPipeline(OpaqueIndirectDepthPSO ? OpaqueIndirectDepthPSO : IndirectDepthPSO);
            Cmd.SetPushConstants(&DrawPC, sizeof(DrawPC));
            Cmd.DrawIndexedIndirectCount(VisBuf, ArgByteOff, CntBuf, CntByteOff, MeshletInstCount, sizeof(FGPUDrawIndexedIndirectCommand));

            // 2. Alpha-masked / double-sided pass
            Cmd.SetGraphicsPipeline(IndirectDepthPSO);
            Cmd.SetPushConstants(&DrawPC, sizeof(DrawPC));
            Cmd.DrawIndexedIndirectCount(MaskedVisBuf, ArgByteOff, MaskedCntBuf, CntByteOff, MeshletInstCount, sizeof(FGPUDrawIndexedIndirectCommand));
        }
    };

    // Shared sequential cull (reuses ContextIdx = 0)
    auto RecordSharedSequentialCull = [this, GPUScene, ActiveCullViewsBuf, ActiveReadbackBuf, bUseMeshNow, MeshletInstCount, SlotCap, PostCullListAccess, PostCullCntAccess]
                                      (FRHICommandList& Cmd, uint32 ViewIdx)
    {
        auto VisBuf        = SharedCullCtx.VisibleListOrArgsBuffer;
        auto CntBuf        = SharedCullCtx.VisibleCountBuffer;
        auto TaskBuf       = SharedCullCtx.MeshTaskArgsBuffer;
        auto MaskedVisBuf  = SharedCullCtx.MaskedListOrArgsBuffer;
        auto MaskedCntBuf  = SharedCullCtx.MaskedCountBuffer;
        auto MaskedTaskBuf = SharedCullCtx.MaskedMeshTaskArgsBuffer;
        const uint32 GroupsX = (MeshletInstCount + 63u) / 64u;

        Cmd.TransitionBuffer(CntBuf,       PostCullCntAccess,  ERHIAccess::CopyDst);
        Cmd.TransitionBuffer(MaskedCntBuf, PostCullCntAccess,  ERHIAccess::CopyDst);
        Cmd.TransitionBuffer(VisBuf,       PostCullListAccess, ERHIAccess::UAVCompute);
        Cmd.TransitionBuffer(MaskedVisBuf, PostCullListAccess, ERHIAccess::UAVCompute);
        Cmd.FillBuffer(CntBuf, 0, 4, 0);
        Cmd.FillBuffer(MaskedCntBuf, 0, 4, 0);
        Cmd.TransitionBuffer(CntBuf,       ERHIAccess::CopyDst, ERHIAccess::UAVCompute);
        Cmd.TransitionBuffer(MaskedCntBuf, ERHIAccess::CopyDst, ERHIAccess::UAVCompute);

        FShadowCullPC CullPC{};
        CullPC.ShadowViewsBufIdx        = ActiveCullViewsBuf->GetBindlessIndex();
        CullPC.ViewIndex                = ViewIdx;
        CullPC.InstanceBufferIdx        = GPUScene->InstanceBuffer->GetBindlessIndex();
        CullPC.MeshletBufferIdx         = GPUScene->MeshletBuffer->GetBindlessIndex();
        CullPC.MeshletInstanceBufferIdx = GPUScene->MeshletInstanceBuffer->GetBindlessIndex();
        CullPC.VisibleListOrArgsIdx     = VisBuf->GetBindlessIndex();
        CullPC.VisibleCountIdx          = CntBuf->GetBindlessIndex();
        CullPC.MeshTaskArgsIdx          = TaskBuf ? TaskBuf->GetBindlessIndex() : 0u;
        CullPC.MeshletInstanceCount     = MeshletInstCount;
        CullPC.bEmitDrawIndexedArgs     = bUseMeshNow ? 0u : 1u;
        CullPC.FirstViewIndex           = 0u;
        CullPC.PerViewSlotCapacity      = SlotCap;
        CullPC.bParallelMultiView       = 0u;
        CullPC.MaskedListOrArgsIdx      = MaskedVisBuf->GetBindlessIndex();
        CullPC.MaskedCountIdx           = MaskedCntBuf->GetBindlessIndex();
        CullPC.MaskedMeshTaskArgsIdx    = MaskedTaskBuf ? MaskedTaskBuf->GetBindlessIndex() : 0u;

        Cmd.SetComputePipeline(CullPSO);
        Cmd.SetPushConstants(&CullPC, sizeof(CullPC));
        Cmd.Dispatch(GroupsX, 1u, 1u);

        if (ActiveReadbackBuf && ViewIdx < FShadowCullingContext::MaxTotalShadowViews)
        {
            Cmd.TransitionBuffer(CntBuf, ERHIAccess::UAVCompute, ERHIAccess::CopySrc);
            Cmd.CopyBuffer(CntBuf, 0, ActiveReadbackBuf, static_cast<uint64>(ViewIdx) * sizeof(uint32), sizeof(uint32));
        }

        if (bUseMeshNow)
        {
            Cmd.TransitionBuffer(CntBuf,        ActiveReadbackBuf ? ERHIAccess::CopySrc : ERHIAccess::UAVCompute, ERHIAccess::SRVCompute);
            Cmd.TransitionBuffer(MaskedCntBuf,  ERHIAccess::UAVCompute, ERHIAccess::SRVCompute);
            Cmd.TransitionBuffer(TaskBuf,       ERHIAccess::IndirectArgs, ERHIAccess::UAVCompute);
            Cmd.TransitionBuffer(MaskedTaskBuf, ERHIAccess::IndirectArgs, ERHIAccess::UAVCompute);
            Cmd.SetComputePipeline(BuildTaskArgsPSO);
            Cmd.SetPushConstants(&CullPC, sizeof(CullPC));
            Cmd.Dispatch(1u, 1u, 1u);

            Cmd.TransitionBuffer(TaskBuf,       ERHIAccess::UAVCompute, ERHIAccess::IndirectArgs);
            Cmd.TransitionBuffer(MaskedTaskBuf, ERHIAccess::UAVCompute, ERHIAccess::IndirectArgs);
            Cmd.TransitionBuffer(VisBuf,        ERHIAccess::UAVCompute, ERHIAccess::SRVGraphics);
            Cmd.TransitionBuffer(MaskedVisBuf,  ERHIAccess::UAVCompute, ERHIAccess::SRVGraphics);
            Cmd.TransitionBuffer(CntBuf,        ERHIAccess::SRVCompute, ERHIAccess::SRVGraphics);
            Cmd.TransitionBuffer(MaskedCntBuf,  ERHIAccess::SRVCompute, ERHIAccess::SRVGraphics);
        }
        else
        {
            Cmd.TransitionBuffer(CntBuf,       ActiveReadbackBuf ? ERHIAccess::CopySrc : ERHIAccess::UAVCompute, ERHIAccess::IndirectArgs);
            Cmd.TransitionBuffer(MaskedCntBuf, ERHIAccess::UAVCompute, ERHIAccess::IndirectArgs);
            Cmd.TransitionBuffer(VisBuf,       ERHIAccess::UAVCompute, ERHIAccess::IndirectArgs);
            Cmd.TransitionBuffer(MaskedVisBuf, ERHIAccess::UAVCompute, ERHIAccess::IndirectArgs);
        }
    };

    // Shared sequential raster (reads ContextIdx = 0 culled results)
    auto RecordSharedSequentialRaster = [RecordDrawCulledView]
                                        (FRHICommandList& Cmd,
                                         uint32 ViewIdx,
                                         const FIntPoint& RenderArea,
                                         uint32 VX, uint32 VY, uint32 VW, uint32 VH,
                                         ELoadOp DepthLoadOp,
                                         const FRHITextureRef& DepthTex,
                                         const FMatrix& ViewProj,
                                         bool bOrthoCascade,
                                         const TArray<FSkinnedShadowDrawItem>* SkinnedPtr,
                                         const std::function<void(FRHICommandList&, const FMatrix&, const TArray<FSkinnedShadowDrawItem>&, bool)>& DrawSkinnedFn)
    {
        FRHIRenderingInfo Info;
        Info.RenderArea = RenderArea;
        Info.DepthAttachment = { DepthTex, DepthLoadOp, EStoreOp::Store, 0.0f };
        Cmd.BeginRendering(Info);
        RecordDrawCulledView(Cmd, ViewIdx, 0u, VX, VY, VW, VH);
        if (SkinnedPtr && !SkinnedPtr->empty())
        {
            DrawSkinnedFn(Cmd, ViewProj, *SkinnedPtr, bOrthoCascade);
        }
        Cmd.EndRendering();
    };

    // ------------------------------------------------------------------------
    // Optional Parallel Mode Front-End: Single 2D Dispatch culls ALL shadow views simultaneously
    // ------------------------------------------------------------------------
    if (bParallelMode)
    {
        TArray<FRDGTextureUsage> UploadTexReads;
        if (bHasContactMask && ContactMaskForUpload.IsValid())
        {
            UploadTexReads.push_back({ ContactMaskForUpload, ERHIAccess::SRVCompute });
        }
        TArray<FRDGBufferUsage> CullWrites = {
            { ShadowDataH,       ERHIAccess::CopyDst },
            { CullViewsH,        ERHIAccess::CopyDst },
            { SharedVisListH,    ERHIAccess::UAVCompute },
            { SharedVisCntH,     ERHIAccess::UAVCompute },
            { SharedMaskedListH, ERHIAccess::UAVCompute },
            { SharedMaskedCntH,  ERHIAccess::UAVCompute }
        };
        if (bUseMeshNow)
        {
            CullWrites.push_back({ SharedTaskArgsH,       ERHIAccess::UAVCompute });
            CullWrites.push_back({ SharedMaskedTaskArgsH, ERHIAccess::UAVCompute });
        }

        Builder.AddPass("Shadow_ParallelCull", UploadTexReads, {}, {}, CullWrites,
            [this, GPUScene, ActiveCullViewsBuf, ActiveReadbackBuf, UploadFrameShadowData,
             bUseMeshNow, MeshletInstCount, SlotCap, FirstCullView, NumCullViews, ActiveViewCount,
             PostCullListAccess, PostCullCntAccess](FRDGPassExecuteContext& Ctx)
        {
            UploadFrameShadowData(Ctx);

            auto& Cmd = Ctx.RHICmdList;
            auto VisBuf        = SharedCullCtx.VisibleListOrArgsBuffer;
            auto CntBuf        = SharedCullCtx.VisibleCountBuffer;
            auto TaskBuf       = SharedCullCtx.MeshTaskArgsBuffer;
            auto MaskedVisBuf  = SharedCullCtx.MaskedListOrArgsBuffer;
            auto MaskedCntBuf  = SharedCullCtx.MaskedCountBuffer;
            auto MaskedTaskBuf = SharedCullCtx.MaskedMeshTaskArgsBuffer;
            const uint32 GroupsX = (MeshletInstCount + 63u) / 64u;

            Cmd.TransitionBuffer(CntBuf,       PostCullCntAccess,  ERHIAccess::CopyDst);
            Cmd.TransitionBuffer(MaskedCntBuf, PostCullCntAccess,  ERHIAccess::CopyDst);
            Cmd.TransitionBuffer(VisBuf,       PostCullListAccess, ERHIAccess::UAVCompute);
            Cmd.TransitionBuffer(MaskedVisBuf, PostCullListAccess, ERHIAccess::UAVCompute);
            Cmd.FillBuffer(CntBuf, 0, static_cast<uint64>(ActiveViewCount) * sizeof(uint32), 0u);
            Cmd.FillBuffer(MaskedCntBuf, 0, static_cast<uint64>(ActiveViewCount) * sizeof(uint32), 0u);
            Cmd.TransitionBuffer(CntBuf,       ERHIAccess::CopyDst, ERHIAccess::UAVCompute);
            Cmd.TransitionBuffer(MaskedCntBuf, ERHIAccess::CopyDst, ERHIAccess::UAVCompute);

            FShadowCullPC CullPC{};
            CullPC.ShadowViewsBufIdx        = ActiveCullViewsBuf->GetBindlessIndex();
            CullPC.ViewIndex                = FirstCullView;
            CullPC.InstanceBufferIdx        = GPUScene->InstanceBuffer->GetBindlessIndex();
            CullPC.MeshletBufferIdx         = GPUScene->MeshletBuffer->GetBindlessIndex();
            CullPC.MeshletInstanceBufferIdx = GPUScene->MeshletInstanceBuffer->GetBindlessIndex();
            CullPC.VisibleListOrArgsIdx     = VisBuf->GetBindlessIndex();
            CullPC.VisibleCountIdx          = CntBuf->GetBindlessIndex();
            CullPC.MeshTaskArgsIdx          = TaskBuf ? TaskBuf->GetBindlessIndex() : 0u;
            CullPC.MeshletInstanceCount     = MeshletInstCount;
            CullPC.bEmitDrawIndexedArgs     = bUseMeshNow ? 0u : 1u;
            CullPC.FirstViewIndex           = FirstCullView;
            CullPC.PerViewSlotCapacity      = SlotCap;
            CullPC.bParallelMultiView       = 1u;
            CullPC.MaskedListOrArgsIdx      = MaskedVisBuf->GetBindlessIndex();
            CullPC.MaskedCountIdx           = MaskedCntBuf->GetBindlessIndex();
            CullPC.MaskedMeshTaskArgsIdx    = MaskedTaskBuf ? MaskedTaskBuf->GetBindlessIndex() : 0u;

            Cmd.SetComputePipeline(CullPSO);
            Cmd.SetPushConstants(&CullPC, sizeof(CullPC));
            Cmd.Dispatch(GroupsX, NumCullViews, 1u);

            if (ActiveReadbackBuf)
            {
                Cmd.TransitionBuffer(CntBuf, ERHIAccess::UAVCompute, ERHIAccess::CopySrc);
                Cmd.CopyBuffer(CntBuf, 0, ActiveReadbackBuf, 0, static_cast<uint64>(ActiveViewCount) * sizeof(uint32));
            }

            if (bUseMeshNow)
            {
                Cmd.TransitionBuffer(CntBuf,        ActiveReadbackBuf ? ERHIAccess::CopySrc : ERHIAccess::UAVCompute, ERHIAccess::SRVCompute);
                Cmd.TransitionBuffer(MaskedCntBuf,  ERHIAccess::UAVCompute, ERHIAccess::SRVCompute);
                Cmd.TransitionBuffer(TaskBuf,       ERHIAccess::IndirectArgs, ERHIAccess::UAVCompute);
                Cmd.TransitionBuffer(MaskedTaskBuf, ERHIAccess::IndirectArgs, ERHIAccess::UAVCompute);
                Cmd.SetComputePipeline(BuildTaskArgsPSO);
                Cmd.SetPushConstants(&CullPC, sizeof(CullPC));
                Cmd.Dispatch(NumCullViews, 1u, 1u);

                Cmd.TransitionBuffer(TaskBuf,       ERHIAccess::UAVCompute, ERHIAccess::IndirectArgs);
                Cmd.TransitionBuffer(MaskedTaskBuf, ERHIAccess::UAVCompute, ERHIAccess::IndirectArgs);
                Cmd.TransitionBuffer(VisBuf,        ERHIAccess::UAVCompute, ERHIAccess::SRVGraphics);
                Cmd.TransitionBuffer(MaskedVisBuf,  ERHIAccess::UAVCompute, ERHIAccess::SRVGraphics);
                Cmd.TransitionBuffer(CntBuf,        ERHIAccess::SRVCompute, ERHIAccess::SRVGraphics);
                Cmd.TransitionBuffer(MaskedCntBuf,  ERHIAccess::SRVCompute, ERHIAccess::SRVGraphics);
            }
            else
            {
                Cmd.TransitionBuffer(CntBuf,       ActiveReadbackBuf ? ERHIAccess::CopySrc : ERHIAccess::UAVCompute, ERHIAccess::IndirectArgs);
                Cmd.TransitionBuffer(MaskedCntBuf, ERHIAccess::UAVCompute, ERHIAccess::IndirectArgs);
                Cmd.TransitionBuffer(VisBuf,       ERHIAccess::UAVCompute, ERHIAccess::IndirectArgs);
                Cmd.TransitionBuffer(MaskedVisBuf, ERHIAccess::UAVCompute, ERHIAccess::IndirectArgs);
            }
        });
    }

    // ------------------------------------------------------------------------
    // 1. Directional CSM Passes (4 independent RDG passes for per-cascade GPU timings)
    // ------------------------------------------------------------------------
    if (bDirShadow)
    {
        for (uint32 c = 0; c < CascadeCount; ++c)
        {
            TArray<FRDGTextureUsage> TexReads;
            if (c > 0) TexReads.push_back({ AtlasHandle, ERHIAccess::DSVWrite });
            if (!bParallelMode && c == 0 && bHasContactMask && ContactMaskForUpload.IsValid())
            {
                TexReads.push_back({ ContactMaskForUpload, ERHIAccess::SRVCompute });
            }
            TArray<FRDGTextureUsage> TexWrites = { { AtlasHandle, ERHIAccess::DSVWrite } };

            TArray<FRDGBufferUsage> BufReads;
            TArray<FRDGBufferUsage> BufWrites;
            if (!bParallelMode && c == 0) BufWrites.push_back({ ShadowDataH, ERHIAccess::CopyDst });
            if (bRunGPUDriven)
            {
                if (bParallelMode)
                {
                    BufReads.push_back({ CullViewsH,        ERHIAccess::SRVGraphics });
                    BufReads.push_back({ SharedVisListH,    PostCullListAccess });
                    BufReads.push_back({ SharedVisCntH,     PostCullCntAccess });
                    BufReads.push_back({ SharedMaskedListH, PostCullListAccess });
                    BufReads.push_back({ SharedMaskedCntH,  PostCullCntAccess });
                    if (bUseMeshNow)
                    {
                        BufReads.push_back({ SharedTaskArgsH,       ERHIAccess::IndirectArgs });
                        BufReads.push_back({ SharedMaskedTaskArgsH, ERHIAccess::IndirectArgs });
                    }
                }
                else
                {
                    if (c == 0) BufWrites.push_back({ CullViewsH, ERHIAccess::CopyDst });
                    else        BufReads.push_back({ CullViewsH, ERHIAccess::SRVCompute });
                    BufWrites.push_back({ SharedVisListH,    ERHIAccess::UAVCompute });
                    BufWrites.push_back({ SharedVisCntH,     ERHIAccess::UAVCompute });
                    BufWrites.push_back({ SharedMaskedListH, ERHIAccess::UAVCompute });
                    BufWrites.push_back({ SharedMaskedCntH,  ERHIAccess::UAVCompute });
                    if (bUseMeshNow)
                    {
                        BufWrites.push_back({ SharedTaskArgsH,       ERHIAccess::UAVCompute });
                        BufWrites.push_back({ SharedMaskedTaskArgsH, ERHIAccess::UAVCompute });
                    }
                }
            }

            if (!bParallelMode && bRunGPUDriven)
            {
                TArray<FRDGTextureUsage> CullTexReads;
                if (c == 0 && bHasContactMask && ContactMaskForUpload.IsValid())
                {
                    CullTexReads.push_back({ ContactMaskForUpload, ERHIAccess::SRVCompute });
                }
                TArray<FRDGBufferUsage> CullBufReads;
                TArray<FRDGBufferUsage> CullBufWrites;
                if (c == 0)
                {
                    CullBufWrites.push_back({ ShadowDataH, ERHIAccess::CopyDst });
                    CullBufWrites.push_back({ CullViewsH,  ERHIAccess::CopyDst });
                }
                else
                {
                    CullBufReads.push_back({ CullViewsH, ERHIAccess::SRVCompute });
                }
                CullBufWrites.push_back({ SharedVisListH,    PostCullListAccess });
                CullBufWrites.push_back({ SharedVisCntH,     PostCullCntAccess });
                CullBufWrites.push_back({ SharedMaskedListH, PostCullListAccess });
                CullBufWrites.push_back({ SharedMaskedCntH,  PostCullCntAccess });
                if (bUseMeshNow)
                {
                    CullBufWrites.push_back({ SharedTaskArgsH,       ERHIAccess::IndirectArgs });
                    CullBufWrites.push_back({ SharedMaskedTaskArgsH, ERHIAccess::IndirectArgs });
                }

                Builder.AddPass(FString(GCascadePassNames[c]) + "_Cull", CullTexReads, {}, CullBufReads, CullBufWrites,
                    [c, UploadFrameShadowData, RecordSharedSequentialCull](FRDGPassExecuteContext& Ctx)
                {
                    if (c == 0) UploadFrameShadowData(Ctx);
                    RecordSharedSequentialCull(Ctx.RHICmdList, c);
                });

                TArray<FRDGBufferUsage> RastBufReads = {
                    { CullViewsH,        ERHIAccess::SRVGraphics },
                    { SharedVisListH,    PostCullListAccess },
                    { SharedVisCntH,     PostCullCntAccess },
                    { SharedMaskedListH, PostCullListAccess },
                    { SharedMaskedCntH,  PostCullCntAccess }
                };
                if (bUseMeshNow)
                {
                    RastBufReads.push_back({ SharedTaskArgsH,       ERHIAccess::IndirectArgs });
                    RastBufReads.push_back({ SharedMaskedTaskArgsH, ERHIAccess::IndirectArgs });
                }

                Builder.AddPass(FString(GCascadePassNames[c]) + "_Raster", TexReads, TexWrites, RastBufReads, {},
                    [this, c, AtlasHandle, RecordSharedSequentialRaster, DrawSkinnedShadowItems,
                     CascadeVPs, SkinnedCopy, QuadrantRes](FRDGPassExecuteContext& Ctx)
                {
                    if (!DepthPSO) return;
                    auto AtlasTex = Ctx.GetTexture(AtlasHandle);
                    const uint32 QX = (c & 1u) * QuadrantRes;
                    const uint32 QY = ((c >> 1u) & 1u) * QuadrantRes;
                    const ELoadOp LoadOp = (c == 0) ? ELoadOp::Clear : ELoadOp::Load;
                    const FIntPoint Area{ static_cast<int32>(AtlasResolution), static_cast<int32>(AtlasResolution) };
                    RecordSharedSequentialRaster(
                        Ctx.RHICmdList, c, Area, QX, QY, QuadrantRes, QuadrantRes,
                        LoadOp, AtlasTex, CascadeVPs[c], true, &SkinnedCopy, DrawSkinnedShadowItems);
                });
                continue;
            }

            Builder.AddPass(GCascadePassNames[c], TexReads, TexWrites, BufReads, BufWrites,
                [this, c, AtlasHandle, UploadFrameShadowData, RecordDrawCulledView,
                 DrawShadowProxyFallback, DrawSkinnedShadowItems,
                 bParallelMode, CascadeVPs, SkinnedCopy, &Scene, QuadrantRes](FRDGPassExecuteContext& Ctx)
            {
                if (!DepthPSO) return;
                if (!bParallelMode && c == 0)
                {
                    UploadFrameShadowData(Ctx);
                }

                auto AtlasTex = Ctx.GetTexture(AtlasHandle);
                const uint32 QX = (c & 1u) * QuadrantRes;
                const uint32 QY = ((c >> 1u) & 1u) * QuadrantRes;
                const ELoadOp LoadOp = (c == 0) ? ELoadOp::Clear : ELoadOp::Load;
                const FIntPoint Area{ static_cast<int32>(AtlasResolution), static_cast<int32>(AtlasResolution) };

                if (bParallelMode)
                {
                    auto& Cmd = Ctx.RHICmdList;
                    FRHIRenderingInfo Info;
                    Info.RenderArea = Area;
                    Info.DepthAttachment = { AtlasTex, LoadOp, EStoreOp::Store, 0.0f };
                    Cmd.BeginRendering(Info);
                    RecordDrawCulledView(Cmd, c, c, QX, QY, QuadrantRes, QuadrantRes);
                    if (!SkinnedCopy.empty())
                    {
                        DrawSkinnedShadowItems(Cmd, CascadeVPs[c], SkinnedCopy, true);
                    }
                    Cmd.EndRendering();
                }
                else
                {
                    auto& Cmd = Ctx.RHICmdList;
                    FRHIRenderingInfo Info;
                    Info.RenderArea = Area;
                    Info.DepthAttachment = { AtlasTex, LoadOp, EStoreOp::Store, 0.0f };
                    Cmd.BeginRendering(Info);
                    Cmd.SetGraphicsPipeline(DepthPSO);
                    Cmd.SetViewport(static_cast<float>(QX), static_cast<float>(QY),
                                    static_cast<float>(QuadrantRes), static_cast<float>(QuadrantRes));
                    Cmd.SetScissor(static_cast<int32>(QX), static_cast<int32>(QY), QuadrantRes, QuadrantRes);
                    for (const auto& Proxy : Scene.Primitives)
                    {
                        DrawShadowProxyFallback(Cmd, CascadeVPs[c], Proxy.get(), true);
                    }
                    DrawSkinnedShadowItems(Cmd, CascadeVPs[c], SkinnedCopy, true);
                    Cmd.EndRendering();
                }
            });
        }
    }
    else
    {
        TArray<FRDGTextureUsage> ClearTexReads;
        if (!bParallelMode && bHasContactMask && ContactMaskForUpload.IsValid())
        {
            ClearTexReads.push_back({ ContactMaskForUpload, ERHIAccess::SRVCompute });
        }
        TArray<FRDGBufferUsage> BufWrites = {};
        if (!bParallelMode) BufWrites.push_back({ ShadowDataH, ERHIAccess::CopyDst });
        if (bRunGPUDriven && !bParallelMode) BufWrites.push_back({ CullViewsH, ERHIAccess::CopyDst });

        Builder.AddPass("Shadow_CSM_Clear", ClearTexReads, { { AtlasHandle, ERHIAccess::DSVWrite } }, {}, BufWrites,
            [AtlasHandle, UploadFrameShadowData, bParallelMode](FRDGPassExecuteContext& Ctx)
        {
            if (!bParallelMode)
            {
                UploadFrameShadowData(Ctx);
            }
            FRHIRenderingInfo Info;
            Info.RenderArea = { static_cast<int32>(AtlasResolution), static_cast<int32>(AtlasResolution) };
            Info.DepthAttachment = { Ctx.GetTexture(AtlasHandle), ELoadOp::Clear, EStoreOp::Store, 0.0f };
            Ctx.RHICmdList.BeginRendering(Info);
            Ctx.RHICmdList.EndRendering();
        });
    }

    // ------------------------------------------------------------------------
    // 2. Local Point Light Cube Shadow Passes (1 independent RDG pass per light)
    //    - SharedSequential: 6 faces reuse slot 0 sequentially (cull -> draw)
    //    - PerPassParallel:  single BeginRendering draws all 6 pre-culled slots
    // ------------------------------------------------------------------------
    if (LocalAtlasHandle.IsValid() && LocalShadowCount > 0)
    {
        for (uint32 l = 0; l < LocalShadowCount && l < MaxPointShadowLights; ++l)
        {
            TArray<FRDGTextureUsage> TexReads;
            if (l > 0) TexReads.push_back({ LocalAtlasHandle, ERHIAccess::DSVWrite });
            TArray<FRDGTextureUsage> TexWrites = { { LocalAtlasHandle, ERHIAccess::DSVWrite } };

            TArray<FRDGBufferUsage> BufReads;
            TArray<FRDGBufferUsage> BufWrites;
            if (bRunGPUDriven)
            {
                if (bParallelMode)
                {
                    BufReads.push_back({ CullViewsH,        ERHIAccess::SRVGraphics });
                    BufReads.push_back({ SharedVisListH,    PostCullListAccess });
                    BufReads.push_back({ SharedVisCntH,     PostCullCntAccess });
                    BufReads.push_back({ SharedMaskedListH, PostCullListAccess });
                    BufReads.push_back({ SharedMaskedCntH,  PostCullCntAccess });
                    if (bUseMeshNow)
                    {
                        BufReads.push_back({ SharedTaskArgsH,       ERHIAccess::IndirectArgs });
                        BufReads.push_back({ SharedMaskedTaskArgsH, ERHIAccess::IndirectArgs });
                    }
                }
                else
                {
                    BufReads.push_back({ CullViewsH, ERHIAccess::SRVCompute });
                    BufWrites.push_back({ SharedVisListH,    ERHIAccess::UAVCompute });
                    BufWrites.push_back({ SharedVisCntH,     ERHIAccess::UAVCompute });
                    BufWrites.push_back({ SharedMaskedListH, ERHIAccess::UAVCompute });
                    BufWrites.push_back({ SharedMaskedCntH,  ERHIAccess::UAVCompute });
                    if (bUseMeshNow)
                    {
                        BufWrites.push_back({ SharedTaskArgsH,       ERHIAccess::UAVCompute });
                        BufWrites.push_back({ SharedMaskedTaskArgsH, ERHIAccess::UAVCompute });
                    }
                }
            }

            if (!bParallelMode && bRunGPUDriven)
            {
                for (uint32 f = 0; f < 6u; ++f)
                {
                    const uint32 FlatIdx = l * 6u + f;
                    const uint32 ViewIdx = CascadeCount + FlatIdx;
                    const ELoadOp LoadOp = (l == 0 && f == 0) ? ELoadOp::Clear : ELoadOp::Load;
                    const FString BaseName = FString(GPointLightPassNames[l]) + "_Face" + std::to_string(f);

                    TArray<FRDGBufferUsage> CullBufReads = { { CullViewsH, ERHIAccess::SRVCompute } };
                    TArray<FRDGBufferUsage> CullBufWrites = {
                        { SharedVisListH,    PostCullListAccess },
                        { SharedVisCntH,     PostCullCntAccess },
                        { SharedMaskedListH, PostCullListAccess },
                        { SharedMaskedCntH,  PostCullCntAccess }
                    };
                    if (bUseMeshNow)
                    {
                        CullBufWrites.push_back({ SharedTaskArgsH,       ERHIAccess::IndirectArgs });
                        CullBufWrites.push_back({ SharedMaskedTaskArgsH, ERHIAccess::IndirectArgs });
                    }

                    Builder.AddPass(BaseName + "_Cull", {}, {}, CullBufReads, CullBufWrites,
                        [ViewIdx, RecordSharedSequentialCull](FRDGPassExecuteContext& Ctx)
                    {
                        RecordSharedSequentialCull(Ctx.RHICmdList, ViewIdx);
                    });

                    TArray<FRDGTextureUsage> FaceReads;
                    if (l > 0 || f > 0) FaceReads.push_back({ LocalAtlasHandle, ERHIAccess::DSVWrite });
                    TArray<FRDGBufferUsage> RastBufReads = {
                        { CullViewsH,        ERHIAccess::SRVGraphics },
                        { SharedVisListH,    PostCullListAccess },
                        { SharedVisCntH,     PostCullCntAccess },
                        { SharedMaskedListH, PostCullListAccess },
                        { SharedMaskedCntH,  PostCullCntAccess }
                    };
                    if (bUseMeshNow)
                    {
                        RastBufReads.push_back({ SharedTaskArgsH,       ERHIAccess::IndirectArgs });
                        RastBufReads.push_back({ SharedMaskedTaskArgsH, ERHIAccess::IndirectArgs });
                    }

                    Builder.AddPass(BaseName + "_Raster", FaceReads, TexWrites, RastBufReads, {},
                        [this, l, f, FlatIdx, ViewIdx, LoadOp, LocalAtlasHandle, TileAllocs, LocalFaceVPs,
                         SkinnedCopy, DrawSkinnedShadowItems, RecordSharedSequentialRaster](FRDGPassExecuteContext& Ctx)
                    {
                        auto LocalTex = Ctx.GetTexture(LocalAtlasHandle);
                        if (!LocalTex || !DepthPSO) return;
                        const auto& Alloc = TileAllocs[l];
                        const FIntPoint Area{ static_cast<int32>(LocalAtlasResolution), static_cast<int32>(LocalAtlasResolution) };
                        RecordSharedSequentialRaster(
                            Ctx.RHICmdList, ViewIdx, Area, Alloc.FaceX[f], Alloc.FaceY[f], Alloc.TileSizePx, Alloc.TileSizePx,
                            LoadOp, LocalTex, LocalFaceVPs[FlatIdx], false, &SkinnedCopy, DrawSkinnedShadowItems);
                    });
                }
                continue;
            }

            Builder.AddPass(GPointLightPassNames[l], TexReads, TexWrites, BufReads, BufWrites,
                [this, l, LocalAtlasHandle, TileAllocs, LocalFaceVPs, RecordDrawCulledView,
                 DrawShadowProxyFallback, SkinnedCopy, DrawSkinnedShadowItems, bParallelMode, &Scene](FRDGPassExecuteContext& Ctx)
            {
                auto LocalTex = Ctx.GetTexture(LocalAtlasHandle);
                if (!LocalTex || !DepthPSO) return;
                const auto& Alloc = TileAllocs[l];
                const FIntPoint Area{ static_cast<int32>(LocalAtlasResolution), static_cast<int32>(LocalAtlasResolution) };

                if (bParallelMode)
                {
                    auto& Cmd = Ctx.RHICmdList;
                    FRHIRenderingInfo Info;
                    Info.RenderArea = Area;
                    Info.DepthAttachment = { LocalTex, (l == 0) ? ELoadOp::Clear : ELoadOp::Load, EStoreOp::Store, 0.0f };
                    Cmd.BeginRendering(Info);
                    for (uint32 f = 0; f < 6u; ++f)
                    {
                        const uint32 ViewIdx = CascadeCount + l * 6u + f;
                        RecordDrawCulledView(Cmd, ViewIdx, ViewIdx, Alloc.FaceX[f], Alloc.FaceY[f], Alloc.TileSizePx, Alloc.TileSizePx);
                        if (!SkinnedCopy.empty())
                        {
                            DrawSkinnedShadowItems(Cmd, LocalFaceVPs[l * 6u + f], SkinnedCopy, false);
                        }
                    }
                    Cmd.EndRendering();
                    return;
                }

                for (uint32 f = 0; f < 6u; ++f)
                {
                    const uint32 FlatIdx = l * 6u + f;
                    const ELoadOp LoadOp = (l == 0 && f == 0) ? ELoadOp::Clear : ELoadOp::Load;
                    {
                        auto& Cmd = Ctx.RHICmdList;
                        FRHIRenderingInfo Info;
                        Info.RenderArea = Area;
                        Info.DepthAttachment = { LocalTex, LoadOp, EStoreOp::Store, 0.0f };
                        Cmd.BeginRendering(Info);
                        Cmd.SetGraphicsPipeline(DepthPSO);
                        Cmd.SetViewport(static_cast<float>(Alloc.FaceX[f]), static_cast<float>(Alloc.FaceY[f]),
                                        static_cast<float>(Alloc.TileSizePx), static_cast<float>(Alloc.TileSizePx));
                        Cmd.SetScissor(static_cast<int32>(Alloc.FaceX[f]), static_cast<int32>(Alloc.FaceY[f]),
                                       Alloc.TileSizePx, Alloc.TileSizePx);
                        for (const auto& Proxy : Scene.Primitives)
                        {
                            DrawShadowProxyFallback(Cmd, LocalFaceVPs[FlatIdx], Proxy.get(), false);
                        }
                        if (!SkinnedCopy.empty())
                        {
                            DrawSkinnedShadowItems(Cmd, LocalFaceVPs[FlatIdx], SkinnedCopy, false);
                        }
                        Cmd.EndRendering();
                    }
                }
            });
        }
    }

    return Out;
}
