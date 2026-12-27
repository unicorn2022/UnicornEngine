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
        float Params[4];                // 80..95: Roughness, IOR, EmissiveIntensity, Shape
    };
    static_assert(sizeof(FTranslucentObjectGPU) == 96, "FTranslucentObjectGPU must be 96 bytes");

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
}

FTranslucencyPass::FTranslucencyPass()
{
    Desc.TypeName = "TranslucencyPass";
    Desc.StageId = "Translucency";
    Desc.DisplayName = LOCTEXT("Pass_Translucency", "半透明阶段: 排序前向 PBR 玻璃");
    Desc.Category = LOCTEXT("Cat_Translucency", "半透明");
    Desc.BriefDescription = LOCTEXT("Pass_Translucency_Brief",
        "对场景树上的 TranslucentMesh 节点执行从远到近排序与只读深度测试的 Alpha 混合前向渲染，支持 IOR 菲涅尔反射、GGX 直接高光与水晶/玻璃/能量块程序化几何体。");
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
            EBufferUsageFlags::VertexBuffer | EBufferUsageFlags::CpuVisible,
            FString(Name) + "_VB"
        });
        ShapeMeshes[Idx].IndexBuffer = RHI.CreateBuffer({
            static_cast<uint64>(I.size() * sizeof(uint32)), sizeof(uint32),
            EBufferUsageFlags::IndexBuffer | EBufferUsageFlags::CpuVisible,
            FString(Name) + "_IB"
        });
        if (!ShapeMeshes[Idx].VertexBuffer || !ShapeMeshes[Idx].IndexBuffer) return false;
        ShapeMeshes[Idx].VertexBuffer->UpdateData(V.data(), static_cast<uint64>(V.size() * sizeof(FTranslucentVertex)));
        ShapeMeshes[Idx].IndexBuffer->UpdateData(I.data(), static_cast<uint64>(I.size() * sizeof(uint32)));
        ShapeMeshes[Idx].IndexCount = static_cast<uint32>(I.size());
        return true;
    };

    TArray<FTranslucentVertex> V0, V1, V2;
    TArray<uint32> I0, I1, I2;
    BuildSphere(V0, I0, 50.0f, 28, 18);
    BuildBox(V1, I1, 60.0f, 4.0f, 80.0f);
    BuildBox(V2, I2, 48.0f, 48.0f, 48.0f);

    return UploadShape(0, V0, I0, "TranslucentSphere") &&
           UploadShape(1, V1, I1, "TranslucentPanel") &&
           UploadShape(2, V2, I2, "TranslucentCube");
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
    }

    return TranslucentPSO && CreateProceduralShapes(RHI) && ViewBuffers[0] && ObjectBuffers[0];
}

void FTranslucencyPass::Shutdown()
{
    for (uint32 i = 0; i < GMaxFramesInFlight; ++i)
    {
        ObjectBuffers[i].reset();
        ViewBuffers[i].reset();
    }
    for (int i = 0; i < 3; ++i)
    {
        ShapeMeshes[i].VertexBuffer.reset();
        ShapeMeshes[i].IndexBuffer.reset();
        ShapeMeshes[i].IndexCount = 0;
    }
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
    if (!TranslucentPSO || !TargetHDR.IsValid() || Scene.TranslucentObjects.empty())
    {
        return;
    }

    const uint32 W = static_cast<uint32>(std::max(1, View.ViewportSize.X));
    const uint32 H = static_cast<uint32>(std::max(1, View.ViewportSize.Y));
    const uint32 Slot = static_cast<uint32>(FrameIndex % GMaxFramesInFlight);

    // Back-to-front sorting for correct alpha blending
    TArray<FTranslucentObjectData> Sorted = Scene.TranslucentObjects;
    std::stable_sort(Sorted.begin(), Sorted.end(),
        [&View](const FTranslucentObjectData& A, const FTranslucentObjectData& B)
        {
            return (A.WorldPosition - View.CameraPosition).SizeSquared() >
                   (B.WorldPosition - View.CameraPosition).SizeSquared();
        });
    const uint32 ObjCount = static_cast<uint32>(std::min<size_t>(Sorted.size(), MaxTranslucentObjects));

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

    TArray<FTranslucentObjectGPU> PackedObj(ObjCount);
    TArray<uint32> Shapes(ObjCount);
    for (uint32 i = 0; i < ObjCount; ++i)
    {
        const auto& Obj = Sorted[i];
        std::memcpy(PackedObj[i].LocalToWorld, Obj.LocalToWorld.Data(), sizeof(PackedObj[i].LocalToWorld));
        PackedObj[i].BaseColorAndOpacity[0] = Obj.BaseColor.X;
        PackedObj[i].BaseColorAndOpacity[1] = Obj.BaseColor.Y;
        PackedObj[i].BaseColorAndOpacity[2] = Obj.BaseColor.Z;
        PackedObj[i].BaseColorAndOpacity[3] = Obj.Opacity;
        PackedObj[i].Params[0] = Obj.Roughness;
        PackedObj[i].Params[1] = Obj.IOR;
        PackedObj[i].Params[2] = Obj.EmissiveIntensity;
        PackedObj[i].Params[3] = static_cast<float>(static_cast<uint32>(Obj.Shape));
        Shapes[i] = std::min<uint32>(static_cast<uint32>(Obj.Shape), 2u);
    }

    FRHIBufferRef ActiveViewBuf = ViewBuffers[Slot];
    FRHIBufferRef ActiveObjBuf  = ObjectBuffers[Slot];

    TArray<FRDGTextureUsage> Writes = {
        { TargetHDR,  ERHIAccess::RTV },
        { SceneDepth, ERHIAccess::DSVWrite }
    };

    Builder.AddPass("TranslucencyPass", {}, Writes,
        [this, TargetHDR, SceneDepth, ActiveViewBuf, ActiveObjBuf, V, PackedObj, Shapes, ObjCount, W, H](FRDGPassExecuteContext& Ctx)
    {
        if (!ActiveViewBuf || !ActiveObjBuf || !TranslucentPSO) return;
        auto& Cmd = Ctx.RHICmdList;
        Cmd.UpdateBuffer(ActiveViewBuf, &V, sizeof(V));
        Cmd.UpdateBuffer(ActiveObjBuf, PackedObj.data(), static_cast<uint64>(ObjCount) * sizeof(FTranslucentObjectGPU));

        FRHIRenderingInfo Info;
        Info.RenderArea = { static_cast<int32>(W), static_cast<int32>(H) };
        Info.ColorAttachments = {
            { Ctx.GetTexture(TargetHDR), ELoadOp::Load, EStoreOp::Store, FLinearColor(0, 0, 0, 1) }
        };
        Info.DepthAttachment = { Ctx.GetTexture(SceneDepth), ELoadOp::Load, EStoreOp::Store, 0.0f };

        Cmd.BeginRendering(Info);
        Cmd.SetViewport(0.0f, 0.0f, static_cast<float>(W), static_cast<float>(H));
        Cmd.SetScissor(0, 0, W, H);
        Cmd.SetGraphicsPipeline(TranslucentPSO);

        for (uint32 i = 0; i < ObjCount; ++i)
        {
            const auto& Mesh = ShapeMeshes[Shapes[i]];
            if (!Mesh.VertexBuffer || !Mesh.IndexBuffer || Mesh.IndexCount == 0u) continue;
            Cmd.BindVertexBuffer(Mesh.VertexBuffer, 0);
            Cmd.BindIndexBuffer(Mesh.IndexBuffer, 0, true);

            FTranslucentPC PC{};
            PC.ObjectIndex  = i;
            PC.ViewBufIdx   = ActiveViewBuf->GetBindlessIndex();
            PC.ObjectBufIdx = ActiveObjBuf->GetBindlessIndex();
            PC.Pad          = 0u;
            Cmd.SetPushConstants(&PC, sizeof(PC));
            Cmd.DrawIndexed(Mesh.IndexCount, 1u, 0u, 0, 0u);
        }
        Cmd.EndRendering();
    });
}
