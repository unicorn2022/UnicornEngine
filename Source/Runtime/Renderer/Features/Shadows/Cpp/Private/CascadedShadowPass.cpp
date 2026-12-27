#include "CascadedShadowPass.h"
#include "DynamicRHI.h"
#include "ShaderCompiler.h"

namespace
{
    struct FCSMDepthPC
    {
        float LightMVP[16];
    };
    static_assert(sizeof(FCSMDepthPC) == 64, "FCSMDepthPC must be 64 bytes");

    struct FCSMShadowDataGPU
    {
        float CascadeViewProj[4][16]; // 256B
        float CascadeSplits[4];       //  16B
        uint32 ShadowAtlasTexIdx;     //   4B
        uint32 ShadowSamplerIdx;      //   4B
        float AtlasResolution;        //   4B
        float NormalBiasCm;           //   4B
    };
    static_assert(sizeof(FCSMShadowDataGPU) == 288, "FCSMShadowDataGPU must be 288 bytes");

    FMatrix ComputeCascadeViewProj(
        const FSceneView& View,
        const FVector& LightRayDir,
        float SplitNear,
        float SplitFar,
        uint32 QuadrantRes)
    {
        const FMatrix InvVP = View.InvViewProjMatrix;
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

        // Approximate slice bounding sphere in world space (LH Z-Up, cm)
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

        // Texel snapping in world-origin-anchored light space to eliminate shadow swimming
        constexpr float BackOffset = 3000.0f;
        const FMatrix LightOriginView = FMatrix::LookAtLH(FVector::ZeroVector(), Dir, UpHint);
        const FVector CenterLS = LightOriginView.TransformPosition(Center);
        const float TexelWorld = (Radius * 2.0f) / static_cast<float>(QuadrantRes);
        const float SnappedX = std::floor(CenterLS.X / TexelWorld) * TexelWorld;
        const float SnappedY = std::floor(CenterLS.Y / TexelWorld) * TexelWorld;
        const FMatrix InvLightOriginView = LightOriginView.Inverted();
        const FVector SnappedCenter = InvLightOriginView.TransformPosition(FVector(SnappedX, SnappedY, CenterLS.Z));

        const float DepthRange = Radius * 2.0f + BackOffset + 1000.0f;
        const FMatrix LightView = FMatrix::LookAtLH(SnappedCenter - Dir * (Radius + BackOffset), SnappedCenter, UpHint);
        const FMatrix LightProj = FMatrix::OrthoReversedZ(-Radius, Radius, -Radius, Radius, 10.0f, DepthRange);
        return LightProj * LightView;
    }
}

FCascadedShadowPass::FCascadedShadowPass()
{
    Desc.TypeName = "CascadedShadowPass";
    Desc.StageId = "ShadowMap";
    Desc.DisplayName = LOCTEXT("Pass_CSM", "阴影阶段: 4 级级联阴影 (CSM)");
    Desc.Category = LOCTEXT("Cat_Shadow", "阴影");
    Desc.BriefDescription = LOCTEXT("Pass_CSM_Brief", "基于 4096x4096 4 象限深度图集的主方向光级联阴影，支持 texel-snapping 防抖动、双线性 PCF 与级联平滑混合。");
    Desc.Inputs = {
        { "Scene", LOCTEXT("Pin_Scene", "场景数据"), LOCTEXT("Pin_Scene_D", "可投射阴影的场景代理"), EPassPinDirection::Input, EPassResourceKind::Buffer }
    };
    Desc.Outputs = {
        { "ShadowAtlas", LOCTEXT("Pin_ShadowAtlas", "CSM 阴影图集 (D32F)"), LOCTEXT("Pin_ShadowAtlas_D", "4096x4096 4 级联深度图集"), EPassPinDirection::Output, EPassResourceKind::Texture2D, EPixelFormat::D32_SFLOAT }
    };
    Desc.PrivateResources = {
        { "ShadowDataBuffers[2]", LOCTEXT("Res_CSMData", "双缓冲级联矩阵缓冲"), EPassResourceKind::Buffer, "2x288B SSBO", 0, 576, true }
    };
}

FPassMemoryFootprint FCascadedShadowPass::GetMemoryFootprint(const FIntPoint& /*ViewportSize*/) const
{
    FPassMemoryFootprint FP;
    FP.CpuPersistentBytes = 0;
    FP.GpuPersistentBytes = 576;
    FP.GpuTransientEstBytes = static_cast<uint64>(AtlasResolution) * AtlasResolution * 4; // 16 MB D32F
    return FP;
}

bool FCascadedShadowPass::Initialize(FDynamicRHI& RHI)
{
    NearestClampSampler = RHI.CreateSampler({ ESamplerFilter::Nearest, ESamplerAddressMode::ClampToEdge, 1.0f });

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
        { 0, offsetof(FStaticMeshVertex, Position), EVertexElementType::Float3 }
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

    return DepthPSO && NearestClampSampler && ShadowDataBuffers[0];
}

void FCascadedShadowPass::Shutdown()
{
    for (uint32 i = 0; i < GMaxFramesInFlight; ++i)
    {
        ShadowDataBuffers[i].reset();
    }
    DepthPSO.reset();
    NearestClampSampler.reset();
}

FCascadedShadowData FCascadedShadowPass::AddToRDG(FRDGBuilder& Builder, const FScene& Scene, const FSceneView& View, uint64 FrameIndex)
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

    const float Splits[4] = { 550.0f, 1500.0f, 3800.0f, 10000.0f };
    FMatrix CascadeVPs[4];
    float PrevSplit = View.NearZ;
    const uint32 QuadrantRes = AtlasResolution / 2u;
    for (uint32 c = 0; c < CascadeCount; ++c)
    {
        CascadeVPs[c] = ComputeCascadeViewProj(View, Scene.DirectionalLight.Direction, PrevSplit, Splits[c], QuadrantRes);
        PrevSplit = Splits[c];
    }

    Builder.AddPass("CascadedShadowPass", {},
        { { AtlasHandle, ERHIAccess::DSVWrite } },
        [this, AtlasHandle, ActiveShadowBuf, CascadeVPs, Splits, &Scene, QuadrantRes](FRDGPassExecuteContext& Ctx)
    {
        if (!DepthPSO || !ActiveShadowBuf) return;
        auto AtlasTex = Ctx.GetTexture(AtlasHandle);

        // Update GPU cascade metadata with resolved bindless texture slot
        FCSMShadowDataGPU GPUData{};
        for (uint32 c = 0; c < CascadeCount; ++c)
        {
            std::memcpy(GPUData.CascadeViewProj[c], CascadeVPs[c].Data(), sizeof(GPUData.CascadeViewProj[c]));
            GPUData.CascadeSplits[c] = Splits[c];
        }
        GPUData.ShadowAtlasTexIdx = AtlasTex->GetBindlessIndex();
        GPUData.ShadowSamplerIdx  = NearestClampSampler->GetBindlessIndex();
        GPUData.AtlasResolution   = static_cast<float>(AtlasResolution);
        GPUData.NormalBiasCm      = 1.5f;
        Ctx.RHICmdList.UpdateBuffer(ActiveShadowBuf, &GPUData, sizeof(GPUData));

        FRHIRenderingInfo Info;
        Info.RenderArea = { static_cast<int32>(AtlasResolution), static_cast<int32>(AtlasResolution) };
        Info.DepthAttachment = { AtlasTex, ELoadOp::Clear, EStoreOp::Store, 0.0f };

        auto& Cmd = Ctx.RHICmdList;
        Cmd.BeginRendering(Info);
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
                if (!Proxy || !Proxy->bVisible || !Proxy->bCastShadow ||
                    !Proxy->Mesh || !Proxy->Mesh->VertexBuffer || !Proxy->Mesh->IndexBuffer)
                {
                    continue;
                }
                const auto& LOD0 = Proxy->Mesh->RenderData.LODs[0];
                const FMatrix LightMVP = CascadeVPs[c] * Proxy->LocalToWorld;
                FCSMDepthPC PC{};
                std::memcpy(PC.LightMVP, LightMVP.Data(), sizeof(PC.LightMVP));

                Cmd.BindVertexBuffer(Proxy->Mesh->VertexBuffer, 0);
                Cmd.BindIndexBuffer(Proxy->Mesh->IndexBuffer, 0, true);
                Cmd.SetPushConstants(&PC, sizeof(PC));
                Cmd.DrawIndexed(static_cast<uint32>(LOD0.Indices.size()), 1, 0);
            }
        }

        Cmd.EndRendering();
    });

    return Out;
}
