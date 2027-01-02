#include "TranslucencyPass.h"
#include "DynamicRHI.h"
#include "ShaderCompiler.h"
#include <algorithm>
#include <cmath>
#include <cstring>

namespace
{
    struct FTranslucentVertex
    {
        float Pos[3];
        float Normal[3];
        float UV[2];
    };
    static_assert(sizeof(FTranslucentVertex) == 32, "FTranslucentVertex must be 32 bytes");

    struct FTranslucentPointLightGPU
    {
        float PosAndRadius[4];
        float ColorAndInt[4];
    };

    struct FTranslucentViewGPU
    {
        float ViewProjMatrix[16];                            // 0..63
        float CameraPos[4];                                  // 64..79: xyz + TimeSec
        float SunDirAndInt[4];                               // 80..95: xyz + Intensity
        float SunColorAndCount[4];                           // 96..111: rgb + asfloat(LightCount)
        FTranslucentPointLightGPU PointLights[8];            // 112..367
    };
    static_assert(sizeof(FTranslucentViewGPU) == 368, "FTranslucentViewGPU must be 368 bytes");

    struct FTranslucentObjectGPU
    {
        float LocalToWorld[16];         // 0..63
        float BaseColorAndOpacity[4];   // 64..79
        float Params[4];                // 80..95: Roughness, IOR, EmissiveIntensity, Shape / Transmission
    };
    static_assert(sizeof(FTranslucentObjectGPU) == 96, "FTranslucentObjectGPU must be 96 bytes");

    struct FTransmissiveAssetGPU
    {
        float LocalToWorld[16];         // 0..63
        float BaseColorAndTrans[4];     // 64..79: rgb=BaseColor, w=TransmissionFactor
        float AttenColorAndDist[4];     // 80..95: rgb=AttenuationColor, w=AttenuationDistance
        float Params[4];                // 96..111: x=Roughness, y=IOR, z=ThicknessFactor, w=Metallic
        uint32 TexIndices[4];           // 112..127: x=AlbedoIdx, y=ThickIdx, z=SamplerIdx, w=0
    };
    static_assert(sizeof(FTransmissiveAssetGPU) == 128, "FTransmissiveAssetGPU must be 128 bytes");

    struct FTranslucentPC
    {
        uint32 ObjectIndex;
        uint32 ViewBufIdx;
        uint32 ObjectBufIdx;
        uint32 Pad;
    };

    void BuildSphere(TArray<FTranslucentVertex>& OutV, TArray<uint32>& OutI, float Radius, uint32 Slices, uint32 Stacks)
    {
        for (uint32 st = 0; st <= Stacks; ++st)
        {
            const float V = static_cast<float>(st) / static_cast<float>(Stacks);
            const float Phi = (V - 0.5f) * UNICORN_PI;
            const float CosP = std::cos(Phi);
            const float SinP = std::sin(Phi);
            for (uint32 sl = 0; sl <= Slices; ++sl)
            {
                const float U = static_cast<float>(sl) / static_cast<float>(Slices);
                const float Theta = U * 2.0f * UNICORN_PI;
                const float Nx = CosP * std::cos(Theta);
                const float Ny = CosP * std::sin(Theta);
                const float Nz = SinP;
                OutV.push_back({ { Nx * Radius, Ny * Radius, Nz * Radius }, { Nx, Ny, Nz }, { U, V } });
            }
        }
        const uint32 Stride = Slices + 1;
        for (uint32 st = 0; st < Stacks; ++st)
        {
            for (uint32 sl = 0; sl < Slices; ++sl)
            {
                const uint32 I0 = st * Stride + sl;
                const uint32 I1 = I0 + 1;
                const uint32 I2 = I0 + Stride;
                const uint32 I3 = I2 + 1;
                OutI.push_back(I0); OutI.push_back(I2); OutI.push_back(I1);
                OutI.push_back(I1); OutI.push_back(I2); OutI.push_back(I3);
            }
        }
    }

    void BuildBox(TArray<FTranslucentVertex>& OutV, TArray<uint32>& OutI, float HX, float HY, float HZ)
    {
        struct FFace { float N[3]; float U[3]; float V[3]; float D; };
        const FFace Faces[6] = {
            { { 1, 0, 0 }, { 0, 1, 0 }, { 0, 0, 1 }, HX },
            { {-1, 0, 0 }, { 0,-1, 0 }, { 0, 0, 1 }, HX },
            { { 0, 1, 0 }, {-1, 0, 0 }, { 0, 0, 1 }, HY },
            { { 0,-1, 0 }, { 1, 0, 0 }, { 0, 0, 1 }, HY },
            { { 0, 0, 1 }, { 1, 0, 0 }, { 0, 1, 0 }, HZ },
            { { 0, 0,-1 }, {-1, 0, 0 }, { 0, 1, 0 }, HZ }
        };
        const float SU[4] = { -1, 1, 1, -1 };
        const float SV[4] = { -1, -1, 1, 1 };
        const float TU[4] = { 0, 1, 1, 0 };
        const float TV[4] = { 0, 0, 1, 1 };

        for (int f = 0; f < 6; ++f)
        {
            const uint32 Base = static_cast<uint32>(OutV.size());
            const auto& F = Faces[f];
            const float HalfU = (std::abs(F.U[0]) > 0.5f) ? HX : ((std::abs(F.U[1]) > 0.5f) ? HY : HZ);
            const float HalfV = (std::abs(F.V[0]) > 0.5f) ? HX : ((std::abs(F.V[1]) > 0.5f) ? HY : HZ);
            for (int c = 0; c < 4; ++c)
            {
                const float Px = F.N[0] * F.D + F.U[0] * SU[c] * HalfU + F.V[0] * SV[c] * HalfV;
                const float Py = F.N[1] * F.D + F.U[1] * SU[c] * HalfU + F.V[1] * SV[c] * HalfV;
                const float Pz = F.N[2] * F.D + F.U[2] * SU[c] * HalfU + F.V[2] * SV[c] * HalfV;
                OutV.push_back({ { Px, Py, Pz }, { F.N[0], F.N[1], F.N[2] }, { TU[c], TV[c] } });
            }
            OutI.push_back(Base + 0); OutI.push_back(Base + 1); OutI.push_back(Base + 2);
            OutI.push_back(Base + 0); OutI.push_back(Base + 2); OutI.push_back(Base + 3);
        }
    }

    void BuildOpenCylinder(TArray<FTranslucentVertex>& OutV, TArray<uint32>& OutI, float RadiusBot, float RadiusTop, float ZMin, float ZMax, uint32 Segments)
    {
        for (uint32 i = 0; i <= Segments; ++i)
        {
            const float U = static_cast<float>(i) / static_cast<float>(Segments);
            const float Theta = U * 2.0f * UNICORN_PI;
            const float Cx = std::cos(Theta);
            const float Sy = std::sin(Theta);
            const float Slope = (RadiusBot - RadiusTop) / std::max(ZMax - ZMin, 1e-3f);
            const float NLen = std::sqrt(1.0f + Slope * Slope);
            const float Nx = Cx / NLen;
            const float Ny = Sy / NLen;
            const float Nz = Slope / NLen;
            OutV.push_back({ { Cx * RadiusBot, Sy * RadiusBot, ZMin }, { Nx, Ny, Nz }, { U, 0.0f } });
            OutV.push_back({ { Cx * RadiusTop, Sy * RadiusTop, ZMax }, { Nx, Ny, Nz }, { U, 1.0f } });
        }
        for (uint32 i = 0; i < Segments; ++i)
        {
            const uint32 B0 = i * 2;
            const uint32 T0 = B0 + 1;
            const uint32 B1 = B0 + 2;
            const uint32 T1 = B0 + 3;
            OutI.push_back(B0); OutI.push_back(B1); OutI.push_back(T0);
            OutI.push_back(T0); OutI.push_back(B1); OutI.push_back(T1);
        }
    }

    void BuildHorizontalDisc(TArray<FTranslucentVertex>& OutV, TArray<uint32>& OutI, float HalfSize)
    {
        OutV.push_back({ { -HalfSize, -HalfSize, 0.0f }, { 0.0f, 0.0f, 1.0f }, { 0.0f, 0.0f } });
        OutV.push_back({ {  HalfSize, -HalfSize, 0.0f }, { 0.0f, 0.0f, 1.0f }, { 1.0f, 0.0f } });
        OutV.push_back({ {  HalfSize,  HalfSize, 0.0f }, { 0.0f, 0.0f, 1.0f }, { 1.0f, 1.0f } });
        OutV.push_back({ { -HalfSize,  HalfSize, 0.0f }, { 0.0f, 0.0f, 1.0f }, { 0.0f, 1.0f } });
        OutI.push_back(0); OutI.push_back(1); OutI.push_back(2);
        OutI.push_back(0); OutI.push_back(2); OutI.push_back(3);
    }
}

FTranslucencyPass::FTranslucencyPass()
{
    Desc.TypeName = "TranslucencyPass";
    Desc.StageId = "Translucency";
    Desc.DisplayName = LOCTEXT("Pass_Translucency", "半透明阶段: 排序前向 PBR 玻璃");
    Desc.Category = LOCTEXT("Cat_Translucency", "半透明");
    Desc.BriefDescription = LOCTEXT("Pass_Translucency_Brief",
        "对场景内真实资产的透射/半透明材质截面执行从远到近排序与只读深度测试的 Alpha 混合前向 PBR 渲染（支持 Beer-Lambert 体积吸收与 IOR 菲涅尔反射）。");
    Desc.Inputs = {
        { "SkyAndCloudHDR", LOCTEXT("Pin_SkyCloudHDR", "大气与体积云 HDR"), LOCTEXT("Pin_SkyCloudHDR_D", "待叠加半透明物体的 HDR 画面"), EPassPinDirection::Input, EPassResourceKind::Texture2D, EPixelFormat::R16G16B16A16_SFLOAT },
        { "SceneDepth",     LOCTEXT("Pin_Depth", "场景深度"),               LOCTEXT("Pin_Depth_D", "Reversed-Z 只读深度测试"),         EPassPinDirection::Input, EPassResourceKind::Texture2D, EPixelFormat::D32_SFLOAT }
    };
    Desc.Outputs = {
        { "TranslucentHDR", LOCTEXT("Pin_TransHDR", "含半透明 HDR 颜色"), LOCTEXT("Pin_TransHDR_D", "叠加半透明物体后的 HDR 画面"), EPassPinDirection::Output, EPassResourceKind::Texture2D, EPixelFormat::R16G16B16A16_SFLOAT }
    };
    Desc.PrivateResources = {
        { "TranslucentObjectBuf[2]", LOCTEXT("Res_TransObjBuf", "双缓冲半透明物体列表"), EPassResourceKind::Buffer, "128 × 96B ×2", 0, MaxTranslucentObjects * sizeof(FTranslucentObjectGPU) * GMaxFramesInFlight, true }
    };
}

FPassMemoryFootprint FTranslucencyPass::GetMemoryFootprint(const FIntPoint& /*ViewportSize*/) const
{
    FPassMemoryFootprint FP;
    FP.CpuPersistentBytes = sizeof(FTranslucentViewGPU) * GMaxFramesInFlight;
    FP.GpuPersistentBytes = (sizeof(FTranslucentViewGPU) + MaxTranslucentObjects * sizeof(FTranslucentObjectGPU)) * GMaxFramesInFlight;
    FP.GpuTransientEstBytes = 0;
    return FP;
}

bool FTranslucencyPass::CreateProceduralShapes(FDynamicRHI& RHI)
{
    auto UploadShape = [&](int Idx, const TArray<FTranslucentVertex>& V, const TArray<uint32>& I, const char* Name) -> bool
    {
        ShapeMeshes[Idx].VertexBuffer = RHI.CreateBuffer({
            static_cast<uint64>(V.size() * sizeof(FTranslucentVertex)), sizeof(FTranslucentVertex),
            EBufferUsageFlags::VertexBuffer,
            FString(Name) + "_VB"
        }, V.data());
        ShapeMeshes[Idx].IndexBuffer = RHI.CreateBuffer({
            static_cast<uint64>(I.size() * sizeof(uint32)), sizeof(uint32),
            EBufferUsageFlags::IndexBuffer,
            FString(Name) + "_IB"
        }, I.data());
        if (!ShapeMeshes[Idx].VertexBuffer || !ShapeMeshes[Idx].IndexBuffer) return false;
        ShapeMeshes[Idx].IndexCount = static_cast<uint32>(I.size());
        return true;
    };

    TArray<FTranslucentVertex> V0, V1, V2, V3, V4, V5;
    TArray<uint32> I0, I1, I2, I3, I4, I5;
    BuildSphere(V0, I0, 50.0f, 28, 18);
    BuildBox(V1, I1, 60.0f, 4.0f, 80.0f);
    BuildBox(V2, I2, 48.0f, 48.0f, 48.0f);
    BuildOpenCylinder(V3, I3, 50.0f, 50.0f, -50.0f, 50.0f, 32);
    BuildOpenCylinder(V4, I4, 65.0f, 32.0f, 0.0f, 100.0f, 32);
    BuildHorizontalDisc(V5, I5, 100.0f);

    return UploadShape(0, V0, I0, "TranslucentSphere") &&
           UploadShape(1, V1, I1, "TranslucentPanel") &&
           UploadShape(2, V2, I2, "TranslucentCube") &&
           UploadShape(3, V3, I3, "TranslucentBeamCylinder") &&
           UploadShape(4, V4, I4, "TranslucentFireVortex") &&
           UploadShape(5, V5, I5, "TranslucentRuneRing");
}

bool FTranslucencyPass::Initialize(FDynamicRHI& RHI)
{
    auto& SCM = FShaderCompilerManager::Get();
    const auto VSOut = SCM.CompileShader({ "/Features/Translucency/SortedForward/TranslucentPBR.usf", "MainVS", EShaderFrequency::Vertex });
    const auto PSOut = SCM.CompileShader({ "/Features/Translucency/SortedForward/TranslucentPBR.usf", "MainPS", EShaderFrequency::Pixel });
    if (!VSOut.bSuccess || !PSOut.bSuccess)
    {
        return false;
    }

    FVertexLayoutDesc Layout;
    Layout.Stride = sizeof(FTranslucentVertex);
    Layout.Elements = {
        { 0, 0,  EVertexElementType::Float3 }, // Position
        { 1, 12, EVertexElementType::Float3 }, // Normal
        { 2, 24, EVertexElementType::Float2 }  // UV
    };

    FRHIGraphicsPipelineDesc PDesc;
    PDesc.VertexShader = RHI.CreateShader(EShaderFrequency::Vertex, VSOut.SpirvBytes, "MainVS", "TranslucentPBR_VS");
    PDesc.PixelShader  = RHI.CreateShader(EShaderFrequency::Pixel,  PSOut.SpirvBytes, "MainPS", "TranslucentPBR_PS");
    PDesc.VertexLayout = Layout;
    PDesc.ColorAttachmentFormats = { EPixelFormat::R16G16B16A16_SFLOAT };
    PDesc.DepthAttachmentFormat  = EPixelFormat::D32_SFLOAT;
    PDesc.CullMode = ECullMode::None;
    PDesc.bDepthTestEnable  = true;
    PDesc.bDepthWriteEnable = false;
    PDesc.DepthCompareOp    = ECompareOp::GreaterOrEqual;
    PDesc.bAlphaBlend       = true;
    PDesc.DebugName = "TranslucentPBRPSO";
    TranslucentPSO = RHI.CreateGraphicsPipelineState(PDesc);

    LinearRepeatSampler = RHI.CreateSampler({ ESamplerFilter::Linear, ESamplerAddressMode::Repeat, 8.0f });

    // Data-driven transmissive/volume asset permutation (matches 48B FStaticMeshVertex layout)
    FShaderPermutationKey AssetPerm;
    AssetPerm.SetBool("TRANSMISSIVE_ASSET", true);
    const auto AVSOut = SCM.CompilePermutation({ "/Features/Translucency/SortedForward/TranslucentPBR.usf", "MainVS", EShaderFrequency::Vertex }, AssetPerm);
    const auto APSOut = SCM.CompilePermutation({ "/Features/Translucency/SortedForward/TranslucentPBR.usf", "MainPS", EShaderFrequency::Pixel }, AssetPerm);
    if (AVSOut.bSuccess && APSOut.bSuccess)
    {
        FVertexLayoutDesc AssetLayout;
        AssetLayout.Stride = sizeof(FStaticMeshVertex);
        AssetLayout.Elements = {
            { 0, offsetof(FStaticMeshVertex, Position), EVertexElementType::Float3 },
            { 1, offsetof(FStaticMeshVertex, Normal),   EVertexElementType::Float3 },
            { 2, offsetof(FStaticMeshVertex, UV),       EVertexElementType::Float2 }
        };
        FRHIGraphicsPipelineDesc APDesc = PDesc;
        APDesc.VertexShader = RHI.CreateShader(EShaderFrequency::Vertex, AVSOut.SpirvBytes, "MainVS", "TranslucentAsset_VS");
        APDesc.PixelShader  = RHI.CreateShader(EShaderFrequency::Pixel,  APSOut.SpirvBytes, "MainPS", "TranslucentAsset_PS");
        APDesc.VertexLayout = AssetLayout;
        APDesc.DebugName = "TranslucentAssetPBRPSO";
        StaticMeshTranslucentPSO = RHI.CreateGraphicsPipelineState(APDesc);
    }

    for (uint32 i = 0; i < GMaxFramesInFlight; ++i)
    {
        ViewBuffers[i] = RHI.CreateBuffer({
            sizeof(FTranslucentViewGPU), 16,
            EBufferUsageFlags::StorageBuffer | EBufferUsageFlags::CpuVisible,
            FString("Translucent_View_") + std::to_string(i)
        });
        ObjectBuffers[i] = RHI.CreateBuffer({
            MaxTranslucentObjects * sizeof(FTranslucentObjectGPU), sizeof(FTranslucentObjectGPU),
            EBufferUsageFlags::StorageBuffer | EBufferUsageFlags::CpuVisible,
            FString("Translucent_Objects_") + std::to_string(i)
        });
        AssetObjectBuffers[i] = RHI.CreateBuffer({
            MaxTranslucentObjects * sizeof(FTransmissiveAssetGPU), sizeof(FTransmissiveAssetGPU),
            EBufferUsageFlags::StorageBuffer | EBufferUsageFlags::CpuVisible,
            FString("Translucent_Assets_") + std::to_string(i)
        });
    }

    return TranslucentPSO && StaticMeshTranslucentPSO && LinearRepeatSampler && CreateProceduralShapes(RHI) && ViewBuffers[0] && ObjectBuffers[0] && AssetObjectBuffers[0];
}

void FTranslucencyPass::Shutdown()
{
    for (uint32 i = 0; i < GMaxFramesInFlight; ++i)
    {
        AssetObjectBuffers[i].reset();
        ObjectBuffers[i].reset();
        ViewBuffers[i].reset();
    }
    for (int i = 0; i < 6; ++i)
    {
        ShapeMeshes[i].VertexBuffer.reset();
        ShapeMeshes[i].IndexBuffer.reset();
        ShapeMeshes[i].IndexCount = 0;
    }
    LinearRepeatSampler.reset();
    StaticMeshTranslucentPSO.reset();
    TranslucentPSO.reset();
}

void FTranslucencyPass::AddToRDG(
    FRDGBuilder& Builder,
    FRDGTextureHandle TargetHDR,
    FRDGTextureHandle SceneDepth,
    const FScene& Scene,
    const FSceneView& View,
    uint64 FrameIndex)
{
    // Collect data-driven translucent/transmissive sections from visible Scene.Primitives
    struct FAssetDrawItem
    {
        FRHIBufferRef VB;
        FRHIBufferRef IB;
        uint32 FirstIndex = 0;
        uint32 IndexCount = 0;
        float DistSq = 0.0f;
        FTransmissiveAssetGPU GPUData{};
    };
    TArray<FAssetDrawItem> AssetDraws;
    const uint32 SampIdx = LinearRepeatSampler ? LinearRepeatSampler->GetBindlessIndex() : 0u;

    for (const auto& Proxy : Scene.Primitives)
    {
        if (!Proxy || !Proxy->bVisible || !Proxy->Mesh || !Proxy->Mesh->VertexBuffer || !Proxy->Mesh->IndexBuffer)
        {
            continue;
        }
        if (Proxy->Mesh->RenderData.LODs.empty()) continue;
        const auto& LOD0 = Proxy->Mesh->RenderData.LODs[0];
        const auto& Mats = Proxy->Mesh->RenderData.Materials;
        const FVector Center = Proxy->LocalToWorld.TransformPosition(
            Proxy->Mesh->RenderData.LocalBounds.bIsValid
                ? (Proxy->Mesh->RenderData.LocalBounds.Min + Proxy->Mesh->RenderData.LocalBounds.Max) * 0.5f
                : FVector::ZeroVector());
        const float DistSq = (Center - View.CameraPosition).SizeSquared();

        for (const auto& Sec : LOD0.Sections)
        {
            if (Sec.MaterialIndex >= Mats.size() || Sec.IndexCount == 0) continue;
            const auto& M = Mats[Sec.MaterialIndex];
            if (!M.IsTranslucent()) continue;

            FAssetDrawItem Item;
            Item.VB = Proxy->Mesh->VertexBuffer;
            Item.IB = Proxy->Mesh->IndexBuffer;
            Item.FirstIndex = Sec.FirstIndex;
            Item.IndexCount = Sec.IndexCount;
            Item.DistSq = DistSq;
            std::memcpy(Item.GPUData.LocalToWorld, Proxy->LocalToWorld.Data(), 64);
            Item.GPUData.BaseColorAndTrans[0] = M.BaseColor[0];
            Item.GPUData.BaseColorAndTrans[1] = M.BaseColor[1];
            Item.GPUData.BaseColorAndTrans[2] = M.BaseColor[2];
            Item.GPUData.BaseColorAndTrans[3] = (M.TransmissionFactor > 0.01f) ? M.TransmissionFactor : (1.0f - M.BaseColor[3]);
            Item.GPUData.AttenColorAndDist[0] = M.AttenuationColor[0];
            Item.GPUData.AttenColorAndDist[1] = M.AttenuationColor[1];
            Item.GPUData.AttenColorAndDist[2] = M.AttenuationColor[2];
            Item.GPUData.AttenColorAndDist[3] = M.AttenuationDistance;
            Item.GPUData.Params[0] = M.Roughness;
            Item.GPUData.Params[1] = M.IOR;
            Item.GPUData.Params[2] = M.ThicknessFactor;
            Item.GPUData.Params[3] = M.Metallic;
            uint32 AlbedoIdx = 0xFFFFu;
            uint32 ThickIdx = 0xFFFFu;
            if (Sec.MaterialIndex < Proxy->Mesh->MaterialAlbedoTextures.size() && Proxy->Mesh->MaterialAlbedoTextures[Sec.MaterialIndex])
            {
                AlbedoIdx = Proxy->Mesh->MaterialAlbedoTextures[Sec.MaterialIndex]->GetBindlessIndex();
            }
            if (Sec.MaterialIndex < Proxy->Mesh->MaterialThicknessTextures.size() && Proxy->Mesh->MaterialThicknessTextures[Sec.MaterialIndex])
            {
                ThickIdx = Proxy->Mesh->MaterialThicknessTextures[Sec.MaterialIndex]->GetBindlessIndex();
            }
            Item.GPUData.TexIndices[0] = AlbedoIdx;
            Item.GPUData.TexIndices[1] = ThickIdx;
            Item.GPUData.TexIndices[2] = SampIdx;
            Item.GPUData.TexIndices[3] = 0u;
            AssetDraws.push_back(std::move(Item));
        }
    }
    std::stable_sort(AssetDraws.begin(), AssetDraws.end(),
        [](const FAssetDrawItem& A, const FAssetDrawItem& B) { return A.DistSq > B.DistSq; });
    if (AssetDraws.size() > MaxTranslucentObjects)
    {
        AssetDraws.resize(MaxTranslucentObjects);
    }

    // Collect procedural translucent scene nodes (e.g. TranslucentMesh crystal sphere / glass panel)
    struct FProcDrawItem
    {
        uint32 ShapeIndex = 0;
        float DistSq = 0.0f;
        FTranslucentObjectGPU GPUData{};
    };
    TArray<FProcDrawItem> ProcDraws;
    ProcDraws.reserve(Scene.TranslucentObjects.size());
    for (const auto& Obj : Scene.TranslucentObjects)
    {
        FProcDrawItem Item;
        const uint32 ShapeRaw = static_cast<uint32>(Obj.Shape);
        Item.ShapeIndex = (ShapeRaw < 6u) ? ShapeRaw : 0u;
        Item.DistSq = (Obj.WorldPosition - View.CameraPosition).SizeSquared();
        std::memcpy(Item.GPUData.LocalToWorld, Obj.LocalToWorld.Data(), 64);
        Item.GPUData.BaseColorAndOpacity[0] = Obj.BaseColor.X;
        Item.GPUData.BaseColorAndOpacity[1] = Obj.BaseColor.Y;
        Item.GPUData.BaseColorAndOpacity[2] = Obj.BaseColor.Z;
        Item.GPUData.BaseColorAndOpacity[3] = Obj.Opacity;
        Item.GPUData.Params[0] = Obj.Roughness;
        Item.GPUData.Params[1] = Obj.IOR;
        Item.GPUData.Params[2] = Obj.EmissiveIntensity;
        Item.GPUData.Params[3] = static_cast<float>(Item.ShapeIndex);
        ProcDraws.push_back(std::move(Item));
    }
    std::stable_sort(ProcDraws.begin(), ProcDraws.end(),
        [](const FProcDrawItem& A, const FProcDrawItem& B) { return A.DistSq > B.DistSq; });
    if (ProcDraws.size() > MaxTranslucentObjects)
    {
        ProcDraws.resize(MaxTranslucentObjects);
    }

    if ((!StaticMeshTranslucentPSO && !TranslucentPSO) || !TargetHDR.IsValid() || (AssetDraws.empty() && ProcDraws.empty()))
    {
        return;
    }

    const uint32 W = static_cast<uint32>(std::max(1, View.ViewportSize.X));
    const uint32 H = static_cast<uint32>(std::max(1, View.ViewportSize.Y));
    const uint32 Slot = static_cast<uint32>(FrameIndex % GMaxFramesInFlight);

    FTranslucentViewGPU V{};
    std::memcpy(V.ViewProjMatrix, View.ViewProjMatrix.Data(), sizeof(V.ViewProjMatrix));
    V.CameraPos[0] = View.CameraPosition.X;
    V.CameraPos[1] = View.CameraPosition.Y;
    V.CameraPos[2] = View.CameraPosition.Z;
    V.CameraPos[3] = View.TimeSeconds;

    const FVector ToSun = Scene.DirectionalLight.bEnabled
        ? (-Scene.DirectionalLight.Direction).GetSafeNormal()
        : FVector(0.28f, 0.34f, 0.90f).GetSafeNormal();
    V.SunDirAndInt[0] = ToSun.X;
    V.SunDirAndInt[1] = ToSun.Y;
    V.SunDirAndInt[2] = ToSun.Z;
    V.SunDirAndInt[3] = Scene.DirectionalLight.bEnabled ? Scene.DirectionalLight.Intensity : 0.0f;

    const uint32 PLCount = static_cast<uint32>(std::min<size_t>(Scene.PointLights.size(), MaxForwardLights));
    V.SunColorAndCount[0] = Scene.DirectionalLight.Color.X;
    V.SunColorAndCount[1] = Scene.DirectionalLight.Color.Y;
    V.SunColorAndCount[2] = Scene.DirectionalLight.Color.Z;
    std::memcpy(&V.SunColorAndCount[3], &PLCount, sizeof(uint32));

    for (uint32 i = 0; i < PLCount; ++i)
    {
        const auto& PL = Scene.PointLights[i];
        V.PointLights[i].PosAndRadius[0] = PL.Position.X;
        V.PointLights[i].PosAndRadius[1] = PL.Position.Y;
        V.PointLights[i].PosAndRadius[2] = PL.Position.Z;
        V.PointLights[i].PosAndRadius[3] = PL.Radius;
        V.PointLights[i].ColorAndInt[0]  = PL.Color.X;
        V.PointLights[i].ColorAndInt[1]  = PL.Color.Y;
        V.PointLights[i].ColorAndInt[2]  = PL.Color.Z;
        V.PointLights[i].ColorAndInt[3]  = PL.Intensity;
    }

    FRHIBufferRef ActiveViewBuf  = ViewBuffers[Slot];
    FRHIBufferRef ActiveObjBuf   = ObjectBuffers[Slot];
    FRHIBufferRef ActiveAssetBuf = AssetObjectBuffers[Slot];

    TArray<FTranslucentObjectGPU> PackedProcs;
    PackedProcs.reserve(ProcDraws.size());
    for (const auto& D : ProcDraws) PackedProcs.push_back(D.GPUData);

    TArray<FTransmissiveAssetGPU> PackedAssets;
    PackedAssets.reserve(AssetDraws.size());
    for (const auto& D : AssetDraws) PackedAssets.push_back(D.GPUData);

    TArray<FRDGTextureUsage> Writes = {
        { TargetHDR,  ERHIAccess::RTV },
        { SceneDepth, ERHIAccess::DSVWrite }
    };

    Builder.AddPass("TranslucencyPass", {}, Writes,
        [this, TargetHDR, SceneDepth, ActiveViewBuf, ActiveObjBuf, ActiveAssetBuf, V,
         ProcDraws = std::move(ProcDraws), PackedProcs = std::move(PackedProcs),
         AssetDraws = std::move(AssetDraws), PackedAssets = std::move(PackedAssets), W, H](FRDGPassExecuteContext& Ctx)
    {
        if (!ActiveViewBuf || (AssetDraws.empty() && ProcDraws.empty())) return;
        auto& Cmd = Ctx.RHICmdList;
        Cmd.UpdateBuffer(ActiveViewBuf, &V, sizeof(V));
        if (ActiveObjBuf && !PackedProcs.empty())
        {
            Cmd.UpdateBuffer(ActiveObjBuf, PackedProcs.data(), static_cast<uint64>(PackedProcs.size()) * sizeof(FTranslucentObjectGPU));
        }
        if (ActiveAssetBuf && !PackedAssets.empty())
        {
            Cmd.UpdateBuffer(ActiveAssetBuf, PackedAssets.data(), static_cast<uint64>(PackedAssets.size()) * sizeof(FTransmissiveAssetGPU));
        }

        FRHIRenderingInfo Info;
        Info.RenderArea = { static_cast<int32>(W), static_cast<int32>(H) };
        Info.ColorAttachments = {
            { Ctx.GetTexture(TargetHDR), ELoadOp::Load, EStoreOp::Store, FLinearColor(0, 0, 0, 1) }
        };
        Info.DepthAttachment = { Ctx.GetTexture(SceneDepth), ELoadOp::Load, EStoreOp::Store, 0.0f };

        Cmd.BeginRendering(Info);
        Cmd.SetViewport(0.0f, 0.0f, static_cast<float>(W), static_cast<float>(H));
        Cmd.SetScissor(0, 0, W, H);

        // 1. Procedural translucent scene nodes (e.g. crystal sphere, glass panel, crystal cube)
        if (TranslucentPSO && ActiveObjBuf && !ProcDraws.empty())
        {
            Cmd.SetGraphicsPipeline(TranslucentPSO);
            for (uint32 i = 0; i < static_cast<uint32>(ProcDraws.size()); ++i)
            {
                const auto& D = ProcDraws[i];
                const auto& Shape = ShapeMeshes[D.ShapeIndex];
                if (!Shape.VertexBuffer || !Shape.IndexBuffer || Shape.IndexCount == 0) continue;
                Cmd.BindVertexBuffer(Shape.VertexBuffer, 0);
                Cmd.BindIndexBuffer(Shape.IndexBuffer, 0, true);

                FTranslucentPC PC{};
                PC.ObjectIndex  = i;
                PC.ViewBufIdx   = ActiveViewBuf->GetBindlessIndex();
                PC.ObjectBufIdx = ActiveObjBuf->GetBindlessIndex();
                PC.Pad          = 0u;
                Cmd.SetPushConstants(&PC, sizeof(PC));
                Cmd.DrawIndexed(Shape.IndexCount, 1u, 0u, 0, 0u);
            }
        }

        // 2. Data-driven transmissive/volume asset meshes (KHR_materials_transmission / KHR_materials_volume)
        if (StaticMeshTranslucentPSO && ActiveAssetBuf && !AssetDraws.empty())
        {
            Cmd.SetGraphicsPipeline(StaticMeshTranslucentPSO);
            for (uint32 i = 0; i < static_cast<uint32>(AssetDraws.size()); ++i)
            {
                const auto& D = AssetDraws[i];
                Cmd.BindVertexBuffer(D.VB, 0);
                Cmd.BindIndexBuffer(D.IB, 0, true);

                FTranslucentPC PC{};
                PC.ObjectIndex  = i;
                PC.ViewBufIdx   = ActiveViewBuf->GetBindlessIndex();
                PC.ObjectBufIdx = ActiveAssetBuf->GetBindlessIndex();
                PC.Pad          = 1u;
                Cmd.SetPushConstants(&PC, sizeof(PC));
                Cmd.DrawIndexed(D.IndexCount, 1u, D.FirstIndex, 0, 0u);
            }
        }
        Cmd.EndRendering();
    });
}
