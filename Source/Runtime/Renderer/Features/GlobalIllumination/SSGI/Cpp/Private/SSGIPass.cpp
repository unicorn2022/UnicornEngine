#include "SSGIPass.h"
#include "DynamicRHI.h"
#include "ShaderCompiler.h"
#include "SharedGpuTypes.h"

namespace
{
    struct FSSGIRayMarchPC
    {
        uint32 ViewBufIdx;
        uint32 DepthIdx;
        uint32 HiZIdx;
        uint32 GBufferBIdx;
        uint32 PrevColorIdx;
        uint32 NoiseIdx;
        uint32 LinearSamplerIdx;
        uint32 NearestSamplerIdx;
        uint32 OutRawUavIdx;
        uint32 Pad0;
        uint32 Pad1;
        uint32 Pad2;
    };
}

FSSGIPass::FSSGIPass()
{
    Desc.TypeName = "SSGIPass";
    Desc.StageId = "GlobalIllumination";
    Desc.DisplayName = LOCTEXT("Pass_SSGI", "全局光照: 屏幕空间 GI (SSGI)");
    Desc.Category = LOCTEXT("Cat_GI", "全局光照");
    Desc.BriefDescription = LOCTEXT("Pass_SSGI_Brief",
        "半分辨率分层光线步进计算屏幕空间近景漫反射反弹与接触遮蔽，原始辐照度直接送交独立 GIDenoiser 阶段降噪。");
    Desc.Inputs = {
        { "SceneDepth",        LOCTEXT("Pin_Depth", "场景深度 (D32F)"),         LOCTEXT("Pin_Depth_D", "反向 Z 深度"), EPassPinDirection::Input, EPassResourceKind::Texture2D, EPixelFormat::D32_SFLOAT },
        { "HiZPyramid",        LOCTEXT("Pin_HiZ", "Hi-Z 深度金字塔"),           LOCTEXT("Pin_HiZ_D", "可选粗粒度遮挡加速"), EPassPinDirection::Input, EPassResourceKind::Texture2D, EPixelFormat::R32G32_SFLOAT, 0.5f },
        { "GBuffer_NormalRoughness", LOCTEXT("Pin_GBuffer_NormalRoughness", "法线/粗糙度/清漆 (NormalRoughness)"), LOCTEXT("Pin_GBB_D", "八面体法线与粗糙度"), EPassPinDirection::Input, EPassResourceKind::Texture2D, EPixelFormat::R16G16B16A16_UNORM },
        { "PrevSceneColorHDR", LOCTEXT("Pin_PrevHDR", "上帧光照颜色"),          LOCTEXT("Pin_PrevHDR_D", "用于多弹射能量反馈"), EPassPinDirection::Input, EPassResourceKind::Texture2D, EPixelFormat::R16G16B16A16_SFLOAT }
    };
    Desc.Outputs = {
        { "SSGIIrradiance", LOCTEXT("Pin_SSGI", "SSGI 原始间接辐照度"), LOCTEXT("Pin_SSGI_D", "RGB=间接光, A=命中置信度"), EPassPinDirection::Output, EPassResourceKind::Texture2D, EPixelFormat::R16G16B16A16_SFLOAT, 0.5f }
    };
    Desc.PrivateResources = {
        { "BlueNoiseLUT", LOCTEXT("Res_SSGI_BN", "时空低差异噪声 LUT"), EPassResourceKind::Texture2D, "128×128 RGBA8", 0, 64 * 1024, true }
    };
}

FPassMemoryFootprint FSSGIPass::GetMemoryFootprint(const FIntPoint& ViewportSize) const
{
    const uint64 HalfW = static_cast<uint64>(std::max(1, ViewportSize.X / 2));
    const uint64 HalfH = static_cast<uint64>(std::max(1, ViewportSize.Y / 2));
    const uint64 HalfPixels = HalfW * HalfH;
    FPassMemoryFootprint FP;
    FP.CpuPersistentBytes = 0;
    FP.GpuPersistentBytes = 128ull * 128ull * 4ull + GMaxFramesInFlight * sizeof(FReSTIRViewUniformGPU);
    FP.GpuTransientEstBytes = HalfPixels * 8ull;
    return FP;
}

void FSSGIPass::CreateBlueNoiseLUT(FDynamicRHI& RHI)
{
    constexpr uint32 Size = 128;
    TArray<uint8> Pixels(Size * Size * 4);
    // R2 quasi-random low-discrepancy sequence tiled across 128x128 with hash scrambling
    constexpr double G = 1.32471795724474602596;
    constexpr double A1 = 1.0 / G;
    constexpr double A2 = 1.0 / (G * G);
    for (uint32 y = 0; y < Size; ++y)
    {
        for (uint32 x = 0; x < Size; ++x)
        {
            const uint32 Idx = y * Size + x;
            const uint32 Hash = (Idx * 1664525u + 1013904223u) ^ (x * 73856093u) ^ (y * 19349663u);
            const double Jx = std::fmod(0.5 + A1 * double(x + y * Size), 1.0);
            const double Jy = std::fmod(0.5 + A2 * double(x * 7u + y * 13u), 1.0);
            const double Jz = double(Hash & 0xFFu) / 255.0;
            const double Jw = double((Hash >> 8u) & 0xFFu) / 255.0;
            const size_t P = static_cast<size_t>(Idx) * 4;
            Pixels[P + 0] = static_cast<uint8>(std::clamp(Jx * 255.0, 0.0, 255.0));
            Pixels[P + 1] = static_cast<uint8>(std::clamp(Jy * 255.0, 0.0, 255.0));
            Pixels[P + 2] = static_cast<uint8>(std::clamp(Jz * 255.0, 0.0, 255.0));
            Pixels[P + 3] = static_cast<uint8>(std::clamp(Jw * 255.0, 0.0, 255.0));
        }
    }

    FRHITextureDesc D;
    D.Width = Size;
    D.Height = Size;
    D.Depth = 1;
    D.MipLevels = 1;
    D.Format = EPixelFormat::R8G8B8A8_UNORM;
    D.Usage = ETextureUsageFlags::Sampled;
    D.DebugName = "SSGI_BlueNoiseLUT";
    BlueNoiseLUT = RHI.CreateTexture2D(D, Pixels.data(), Pixels.size());
}

bool FSSGIPass::Initialize(FDynamicRHI& RHI)
{
    LinearClampSampler  = RHI.CreateSampler({ ESamplerFilter::Linear,  ESamplerAddressMode::ClampToEdge, 1.0f });
    NearestClampSampler = RHI.CreateSampler({ ESamplerFilter::Nearest, ESamplerAddressMode::ClampToEdge, 1.0f });
    CreateBlueNoiseLUT(RHI);

    auto& SCM = FShaderCompilerManager::Get();
    const auto RayOut = SCM.CompileShader({ "/Features/GlobalIllumination/SSGI/SSGIRayMarch.usf", "MainCS", EShaderFrequency::Compute });
    if (!RayOut.bSuccess)
    {
        return false;
    }

    RayMarchPSO = RHI.CreateComputePipelineState(
        RHI.CreateShader(EShaderFrequency::Compute, RayOut.SpirvBytes, "MainCS", "SSGI_RayMarch_CS"), "SSGI_RayMarch_PSO");

    for (uint32 i = 0; i < GMaxFramesInFlight; ++i)
    {
        ViewBuffers[i] = RHI.CreateBuffer(
            { sizeof(FReSTIRViewUniformGPU), sizeof(FReSTIRViewUniformGPU),
              EBufferUsageFlags::StorageBuffer | EBufferUsageFlags::CpuVisible,
              FString("SSGI_View_") + std::to_string(i) });
    }

    return LinearClampSampler && NearestClampSampler && BlueNoiseLUT && RayMarchPSO && ViewBuffers[0];
}

void FSSGIPass::Shutdown()
{
    for (uint32 i = 0; i < GMaxFramesInFlight; ++i)
    {
        ViewBuffers[i].reset();
    }
    BlueNoiseLUT.reset();
    RayMarchPSO.reset();
    NearestClampSampler.reset();
    LinearClampSampler.reset();
}

FRDGTextureHandle FSSGIPass::AddToRDG(
    FRDGBuilder& Builder,
    const FGBufferTargets& GBuffer,
    FRDGTextureHandle HiZHandle,
    FRDGTextureHandle PrevSceneColorHDR,
    const FSceneView& View,
    uint64 FrameIndex)
{
    const uint32 FullW = static_cast<uint32>(std::max(1, View.ViewportSize.X));
    const uint32 FullH = static_cast<uint32>(std::max(1, View.ViewportSize.Y));
    const uint32 HalfW = std::max(1u, FullW / 2u);
    const uint32 HalfH = std::max(1u, FullH / 2u);

    const FRHITextureDesc HalfDesc{
        HalfW, HalfH, 1, 1, EPixelFormat::R16G16B16A16_SFLOAT,
        ETextureUsageFlags::Storage | ETextureUsageFlags::Sampled
    };

    FRDGTextureHandle RawTex = Builder.CreateTexture("SSGI_Raw", HalfDesc);
    if (!GDynamicRHI || !RayMarchPSO)
    {
        return RawTex;
    }

    const uint32 Slot = static_cast<uint32>(FrameIndex % GMaxFramesInFlight);
    FrameSlot = Slot;
    FRHIBufferRef ActiveViewBuf = ViewBuffers[Slot];

    // Uses the exact 352B FReSTIRViewUniformGPU layout consumed by SSGIRayMarch.usf (fixes prior 96B OOB read)
    FReSTIRViewUniformGPU ViewGPU{};
    ViewGPU.ViewProj.StoreFrom(View.ViewProjMatrix);
    ViewGPU.InvViewProj.StoreFrom(View.InvViewProjMatrix);
    ViewGPU.PrevViewProj.StoreFrom(View.PrevViewProjMatrix);
    ViewGPU.CameraPos     = { View.CameraPosition.X, View.CameraPosition.Y, View.CameraPosition.Z };
    ViewGPU.NearZ         = View.NearZ;
    ViewGPU.FarZ          = View.FarZ;
    ViewGPU.FullW         = FullW;
    ViewGPU.FullH         = FullH;
    ViewGPU.HalfW         = HalfW;
    ViewGPU.HalfH         = HalfH;
    ViewGPU.FrameIdx      = FrameCounter;
    ViewGPU.RaySteps      = std::clamp(RaySteps, 4u, 32u);
    ViewGPU.RayRadiusCm   = std::max(30.0f, RayRadiusCm);
    ViewGPU.ThicknessCm   = std::max(5.0f, ThicknessCm);
    ViewGPU.bHasHiZ       = HiZHandle.IsValid() ? 1u : 0u;
    ViewGPU.bHasPrevColor = PrevSceneColorHDR.IsValid() ? 1u : 0u;

    const uint32 GroupsX = (HalfW + 7u) / 8u;
    const uint32 GroupsY = (HalfH + 7u) / 8u;

    TArray<FRDGTextureUsage> RayReads = {
        { GBuffer.SceneDepth, ERHIAccess::SRVCompute },
        { GBuffer.GBufferB,   ERHIAccess::SRVCompute }
    };
    if (HiZHandle.IsValid())         RayReads.push_back({ HiZHandle, ERHIAccess::SRVCompute });
    if (PrevSceneColorHDR.IsValid()) RayReads.push_back({ PrevSceneColorHDR, ERHIAccess::SRVCompute });

    Builder.AddPass("SSGI_RayMarch", RayReads, { { RawTex, ERHIAccess::UAVCompute } },
        [this, ActiveViewBuf, ViewGPU, GBuffer, HiZHandle, PrevSceneColorHDR, RawTex, GroupsX, GroupsY](FRDGPassExecuteContext& Ctx)
    {
        auto& Cmd = Ctx.RHICmdList;
        Cmd.UpdateBuffer(ActiveViewBuf, &ViewGPU, sizeof(ViewGPU));
        Cmd.SetComputePipeline(RayMarchPSO);
        FSSGIRayMarchPC PC{};
        PC.ViewBufIdx        = ActiveViewBuf->GetBindlessIndex();
        PC.DepthIdx          = Ctx.GetTexture(GBuffer.SceneDepth)->GetBindlessIndex();
        PC.HiZIdx            = HiZHandle.IsValid() ? Ctx.GetTexture(HiZHandle)->GetBindlessIndex() : PC.DepthIdx;
        PC.GBufferBIdx       = Ctx.GetTexture(GBuffer.GBufferB)->GetBindlessIndex();
        PC.PrevColorIdx      = PrevSceneColorHDR.IsValid() ? Ctx.GetTexture(PrevSceneColorHDR)->GetBindlessIndex() : PC.GBufferBIdx;
        PC.NoiseIdx          = BlueNoiseLUT->GetBindlessIndex();
        PC.LinearSamplerIdx  = LinearClampSampler->GetBindlessIndex();
        PC.NearestSamplerIdx = NearestClampSampler->GetBindlessIndex();
        PC.OutRawUavIdx      = Ctx.GetTexture(RawTex)->GetBindlessUAVIndex();
        Cmd.SetPushConstants(&PC, sizeof(PC));
        Cmd.Dispatch(GroupsX, GroupsY, 1u);
    });

    ++FrameCounter;
    return RawTex;
}
