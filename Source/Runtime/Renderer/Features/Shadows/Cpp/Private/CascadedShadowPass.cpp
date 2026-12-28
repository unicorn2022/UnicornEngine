#include "CascadedShadowPass.h"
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

    FMatrix ComputeCascadeViewProj(
        const FSceneView& View,
        const FVector& LightRayDir,
        float SplitNear,
        float SplitFar,
        uint32 QuadrantRes,
        float BackOffset,
        float& OutTexelWorld,
        float& OutDepthRange)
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
        OutDepthRange = DepthRange;
        const FMatrix LightView = FMatrix::LookAtLH(SnappedCenter - Dir * (Radius + BackOffset), SnappedCenter, UpHint);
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
    Desc.DisplayName = LOCTEXT("Pass_CSM", "阴影阶段: CSM + 点光源阴影图集");
    Desc.Category = LOCTEXT("Cat_Shadow", "阴影");
    Desc.BriefDescription = LOCTEXT("Pass_CSM_Brief",
        "4096×4096 主方向光 4 级级联阴影（CSM）与按需分配的 2048×2048 局部点光源 6 面立方体阴影图集（最多 8 盏同时投射阴影）。");
    Desc.Inputs = {
        { "Scene", LOCTEXT("Pin_Scene", "场景数据"), LOCTEXT("Pin_Scene_D", "可投射阴影的场景代理与光源"), EPassPinDirection::Input, EPassResourceKind::Buffer }
    };
    Desc.Outputs = {
        { "ShadowAtlas", LOCTEXT("Pin_ShadowAtlas", "CSM 阴影图集 (D32F)"), LOCTEXT("Pin_ShadowAtlas_D", "4096×4096 4 级联深度图集"), EPassPinDirection::Output, EPassResourceKind::Texture2D, EPixelFormat::D32_SFLOAT }
    };
    Desc.PrivateResources = {
        { "ShadowDataBuffers[2]", LOCTEXT("Res_CSMData", "双缓冲阴影矩阵缓冲"), EPassResourceKind::Buffer, "2×3376B SSBO", 0, 2 * sizeof(FCSMShadowDataGPU), true }
    };
}

FPassMemoryFootprint FCascadedShadowPass::GetMemoryFootprint(const FIntPoint& /*ViewportSize*/) const
{
    FPassMemoryFootprint FP;
    FP.CpuPersistentBytes = 0;
    FP.GpuPersistentBytes = 2ull * sizeof(FCSMShadowDataGPU);
    FP.GpuTransientEstBytes = static_cast<uint64>(AtlasResolution) * AtlasResolution * 4ull; // 16 MB D32F
    return FP;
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

    return DepthPSO && NearestClampSampler && LinearWrapSampler && ShadowDataBuffers[0];
}

void FCascadedShadowPass::Shutdown()
{
    for (uint32 i = 0; i < GMaxFramesInFlight; ++i)
    {
        ShadowDataBuffers[i].reset();
    }
    DepthPSO.reset();
    NearestClampSampler.reset();
    LinearWrapSampler.reset();
}

FCascadedShadowData FCascadedShadowPass::AddToRDG(
    FRDGBuilder& Builder,
    const FScene& Scene,
    const FSceneView& View,
    uint64 FrameIndex,
    const TArray<FSkinnedShadowDrawItem>* SkinnedShadowItems)
{
    const uint32 Slot = static_cast<uint32>(FrameIndex % GMaxFramesInFlight);
    FrameSlot = Slot;
    FRHIBufferRef ActiveShadowBuf = ShadowDataBuffers[Slot];

    FRDGTextureHandle AtlasHandle = Builder.CreateTexture("CSM_ShadowAtlas",
        { AtlasResolution, AtlasResolution, 1, 1, EPixelFormat::D32_SFLOAT,
          ETextureUsageFlags::DepthStencil | ETextureUsageFlags::Sampled });

    FCascadedShadowData Out;
    Out.ShadowAtlas = AtlasHandle;
    Out.ShadowDataBuffer = ActiveShadowBuf;
    Out.PointLightShadowSlots.assign(Scene.PointLights.size(), -1);

    const bool bDirShadow = Scene.DirectionalLight.bEnabled && Scene.DirectionalLight.bCastShadow;
    float SceneScale = 1.0f;
    if (Scene.SceneBounds.bIsValid)
    {
        const float SceneRadius = (Scene.SceneBounds.Max - Scene.SceneBounds.Min).Size() * 0.5f;
        SceneScale = std::clamp(SceneRadius / 4000.0f, 1.0f, 12.0f);
    }
    const float Splits[4] = {
        550.0f * SceneScale,
        1500.0f * SceneScale,
        3800.0f * SceneScale,
        10000.0f * SceneScale
    };
    const float BackOffset = 3000.0f * SceneScale;
    FMatrix CascadeVPs[4];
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
                CascadeTexelWorld[c], CascadeDepthRange[c]);
            PrevSplit = Splits[c];
        }
    }
    const FVector SunToLight = (-Scene.DirectionalLight.Direction).GetSafeNormal();

    // Dynamically allocate 512^2 / 256^2 / 128^2 cube shadow tiles sorted by radius/distance priority
    const TArray<FPointShadowTileAlloc> TileAllocs =
        AllocatePointShadowAtlasTiles(Scene.PointLights, View.CameraPosition, MaxPointShadowLights);
    const uint32 LocalShadowCount = static_cast<uint32>(TileAllocs.size());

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
    TArray<FRDGTextureUsage> Writes = { { AtlasHandle, ERHIAccess::DSVWrite } };
    if (LocalAtlasHandle.IsValid())
    {
        Writes.push_back({ LocalAtlasHandle, ERHIAccess::DSVWrite });
    }

    TArray<FSkinnedShadowDrawItem> SkinnedCopy;
    if (SkinnedShadowItems)
    {
        SkinnedCopy = *SkinnedShadowItems;
    }

    Builder.AddPass("CascadedShadowPass", {}, Writes,
        [this, AtlasHandle, LocalAtlasHandle, ActiveShadowBuf, CascadeVPs, Splits, CascadeTexelWorld, CascadeDepthRange, SunToLight, bDirShadow,
         LocalShadowCount, TileAllocs, LocalFaceVPs = std::move(LocalFaceVPs), SkinnedCopy = std::move(SkinnedCopy), &Scene, QuadrantRes](FRDGPassExecuteContext& Ctx)
    {
        if (!DepthPSO || !ActiveShadowBuf) return;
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
        H.ShadowAtlasTexIdx      = AtlasTex->GetBindlessIndex();
        H.ShadowSamplerIdx       = NearestClampSampler->GetBindlessIndex();
        H.AtlasResolution        = static_cast<float>(AtlasResolution);
        H.NormalBiasCm           = 1.5f;
        H.bDirectionalCastShadow = bDirShadow ? 1u : 0u;
        H.LocalShadowAtlasTexIdx = LocalTex ? LocalTex->GetBindlessIndex() : UINT32_MAX;
        H.LocalShadowCount       = LocalShadowCount;
        H.LocalAtlasResolution   = static_cast<float>(LocalAtlasResolution);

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
        Ctx.RHICmdList.UpdateBuffer(ActiveShadowBuf, &GPUData, sizeof(GPUData));

        auto& Cmd = Ctx.RHICmdList;

        auto DrawShadowProxy = [&](const FMatrix& ViewProj, const FPrimitiveSceneProxy* Proxy)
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

            bool bHasMasked = false;
            for (const auto& M : Mats)
            {
                if (M.bAlphaMasked) { bHasMasked = true; break; }
            }

            Cmd.BindVertexBuffer(Proxy->Mesh->VertexBuffer, 0);
            Cmd.BindIndexBuffer(Proxy->Mesh->IndexBuffer, 0, true);

            if (!bHasMasked || LOD0.Sections.empty())
            {
                FCSMDepthPC PC{};
                std::memcpy(PC.LightMVP, LightMVP.Data(), sizeof(PC.LightMVP));
                PC.AlbedoTexIdx = 0xFFFFu;
                PC.SamplerIdx   = WrapSampIdx;
                PC.AlphaCutoff  = 0.5f;
                PC.Flags        = 0u;
                Cmd.SetPushConstants(&PC, sizeof(PC));
                Cmd.DrawIndexed(static_cast<uint32>(LOD0.Indices.size()), 1, 0);
                return;
            }

            for (const auto& Sec : LOD0.Sections)
            {
                if (Sec.IndexCount == 0) continue;
                FCSMDepthPC PC{};
                std::memcpy(PC.LightMVP, LightMVP.Data(), sizeof(PC.LightMVP));
                PC.SamplerIdx = WrapSampIdx;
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
                    PC.Flags        = (AlbedoIdx != 0xFFFFu) ? 1u : 0u;
                }
                Cmd.SetPushConstants(&PC, sizeof(PC));
                Cmd.DrawIndexed(Sec.IndexCount, 1, Sec.FirstIndex);
            }
        };

        // 1. Directional CSM Atlas
        {
            FRHIRenderingInfo Info;
            Info.RenderArea = { static_cast<int32>(AtlasResolution), static_cast<int32>(AtlasResolution) };
            Info.DepthAttachment = { AtlasTex, ELoadOp::Clear, EStoreOp::Store, 0.0f };
            Cmd.BeginRendering(Info);
            if (bDirShadow)
            {
                Cmd.SetGraphicsPipeline(DepthPSO);
                for (uint32 c = 0; c < CascadeCount; ++c)
                {
                    const uint32 QX = (c & 1u) * QuadrantRes;
                    const uint32 QY = ((c >> 1u) & 1u) * QuadrantRes;
                    Cmd.SetViewport(static_cast<float>(QX), static_cast<float>(QY),
                                    static_cast<float>(QuadrantRes), static_cast<float>(QuadrantRes));
                    Cmd.SetScissor(static_cast<int32>(QX), static_cast<int32>(QY), QuadrantRes, QuadrantRes);

                    for (const auto& Proxy : Scene.Primitives)
                    {
                        DrawShadowProxy(CascadeVPs[c], Proxy.get());
                    }
                    for (const auto& Sk : SkinnedCopy)
                    {
                        if (!Sk.VertexBuffer || !Sk.IndexBuffer || Sk.IndexCount == 0) continue;
                        Cmd.BindVertexBuffer(Sk.VertexBuffer, Sk.VertexBufferOffset);
                        Cmd.BindIndexBuffer(Sk.IndexBuffer, 0, true);
                        const FMatrix LightMVP = CascadeVPs[c] * Sk.LocalToWorld;
                        FCSMDepthPC PC{};
                        std::memcpy(PC.LightMVP, LightMVP.Data(), sizeof(PC.LightMVP));
                        PC.AlbedoTexIdx = 0xFFFFu;
                        PC.SamplerIdx   = LinearWrapSampler ? LinearWrapSampler->GetBindlessIndex() : 0u;
                        PC.AlphaCutoff  = 0.5f;
                        PC.Flags        = 0u;
                        Cmd.SetPushConstants(&PC, sizeof(PC));
                        Cmd.DrawIndexed(Sk.IndexCount, 1u, Sk.FirstIndex);
                    }
                }
            }
            Cmd.EndRendering();
        }

        // 2. Local Point Light 6-Face Dynamic Tile Cube Shadow Atlas (512/256/128)
        if (LocalTex && LocalShadowCount > 0)
        {
            FRHIRenderingInfo Info;
            Info.RenderArea = { static_cast<int32>(LocalAtlasResolution), static_cast<int32>(LocalAtlasResolution) };
            Info.DepthAttachment = { LocalTex, ELoadOp::Clear, EStoreOp::Store, 0.0f };
            Cmd.BeginRendering(Info);
            Cmd.SetGraphicsPipeline(DepthPSO);

            for (uint32 l = 0; l < LocalShadowCount; ++l)
            {
                const auto& Alloc = TileAllocs[l];
                for (uint32 f = 0; f < 6u; ++f)
                {
                    const uint32 FlatIdx = l * 6u + f;
                    const uint32 TX = Alloc.FaceX[f];
                    const uint32 TY = Alloc.FaceY[f];
                    const uint32 TileRes = Alloc.TileSizePx;
                    Cmd.SetViewport(static_cast<float>(TX), static_cast<float>(TY),
                                    static_cast<float>(TileRes), static_cast<float>(TileRes));
                    Cmd.SetScissor(static_cast<int32>(TX), static_cast<int32>(TY), TileRes, TileRes);

                    for (const auto& Proxy : Scene.Primitives)
                    {
                        DrawShadowProxy(LocalFaceVPs[FlatIdx], Proxy.get());
                    }
                }
            }

            Cmd.EndRendering();
        }
    });

    return Out;
}
