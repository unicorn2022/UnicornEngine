#include "VirtualShadowMapPass.h"
#include "GPUScene.h"
#include "UE59ExtendedGpuTypes.h"
#include "DynamicRHI.h"
#include "ShaderCompiler.h"

namespace
{
    struct FVSMPagePC
    {
        uint32 VSMUniformBufIdx;
        uint32 DepthTexIdx;
        uint32 SamplerIdx;
        uint32 VirtualPageTableUavIdx;
        uint32 AllocCounterUavIdx;
        uint32 PhysicalMetaUavIdx;
        uint32 Pad0;
        uint32 Pad1;
    };

    struct FVSMPhysicalRasterPC
    {
        uint32 RasterUniformBufIdx;
        uint32 VSMPageTableBufIdx;
        uint32 ShadowClustersBufIdx;
        uint32 ShadowClusterCountBufIdx;
        uint32 InstanceBufferIdx;
        uint32 MeshletBufferIdx;
        uint32 VertexPoolIdx;
        uint32 UniqueVertBufIdx;
        uint32 LocalTriBufIdx;
        uint32 SWClusterListUavIdx;
        uint32 SWClusterCountUavIdx;
        uint32 LargeClusterListUavIdx;
        uint32 LargeClusterCountUavIdx;
        uint32 SWDispatchArgsUavIdx;
        uint32 LargeDrawArgsUavIdx;
        uint32 PhysicalDepthPoolUavIdx;
        uint32 DirtyPageListBufIdx;
        uint32 DirtyPageCountBufIdx;
        uint32 MaxDirtyPages;
        uint32 MaterialBufferIdx;
        uint32 LinearSamplerIdx;
        uint32 Pad0;
        uint32 Pad1;
        uint32 Pad2;
    };
    static_assert(sizeof(FVSMPhysicalRasterPC) == 96, "FVSMPhysicalRasterPC must be 96 bytes");

    struct FContactShadowPC
    {
        uint32 VSMUniformBufIdx;
        uint32 DepthTexIdx;
        uint32 GBufferBIdx;
        uint32 SamplerIdx;
        uint32 OutContactMaskUavIdx;
        uint32 Pad0;
        uint32 Pad1;
        uint32 Pad2;
    };
}

FVirtualShadowMapPass::FVirtualShadowMapPass()
{
    Desc.TypeName = "VirtualShadowMapPass";
    Desc.StageId = "Shadow";
    Desc.DisplayName = LOCTEXT("Pass_VSM", "阴影阶段: UE5.9 虚拟阴影贴图 (VSM 16K 页表 + 接触阴影)");
    Desc.Category = LOCTEXT("Cat_Lighting", "光照与阴影");
    Desc.BriefDescription = LOCTEXT("Pass_VSM_Brief",
        "16K×16K 虚拟阴影页表按需标记、静态物理页跨帧缓存复用与 12 步亚纹素屏幕空间接触阴影补充。");
    Desc.Inputs = {
        { "SceneDepth", LOCTEXT("Pin_Depth", "场景深度 (D32F)"), LOCTEXT("Pin_Depth_D", "反向 Z 深度"), EPassPinDirection::Input, EPassResourceKind::Texture2D, EPixelFormat::D32_SFLOAT },
        { "GBuffer_NormalRoughness", LOCTEXT("Pin_GBB", "法线/粗糙度"), LOCTEXT("Pin_GBB_D", "表面法线"), EPassPinDirection::Input, EPassResourceKind::Texture2D, EPixelFormat::R16G16B16A16_UNORM }
    };
    Desc.Outputs = {
        { "ContactShadowMask", LOCTEXT("Pin_CSMask", "接触阴影遮罩"), LOCTEXT("Pin_CSMask_D", "R32F 微观遮挡"), EPassPinDirection::Output, EPassResourceKind::Texture2D, EPixelFormat::R32_SFLOAT }
    };
}

FPassMemoryFootprint FVirtualShadowMapPass::GetMemoryFootprint(const FIntPoint& ViewportSize) const
{
    FPassMemoryFootprint FP{};
    FP.GpuPersistentBytes = static_cast<uint64>(VirtualPageDim) * VirtualPageDim * sizeof(FVSMVirtualPageEntryGPU) +
                            GMaxFramesInFlight * sizeof(FVSMUniformGPU) + 16ull;
    FP.GpuTransientEstBytes = static_cast<uint64>(std::max(1, ViewportSize.X)) * std::max(1, ViewportSize.Y) * 4ull;
    return FP;
}

FMatrix FVirtualShadowMapPass::ComputeDirectionalVSMViewProj(
    const FScene& Scene,
    const FSceneView& View,
    uint32 InVirtualPageDim,
    float& OutHalfExtentCm,
    FIntPoint* OutSnappedPageOrigin)
{
    float SceneRadius = 2200.0f;
    if (Scene.SceneBounds.bIsValid)
    {
        SceneRadius = std::max(500.0f, (Scene.SceneBounds.Max - Scene.SceneBounds.Min).Size() * 0.5f);
    }
    const float HalfExtent = std::ceil(std::clamp(SceneRadius * 1.15f, 1600.0f, 12000.0f) / 64.0f) * 64.0f;
    OutHalfExtentCm = HalfExtent;

    const FVector LightRayDir = Scene.DirectionalLight.Direction.GetSafeNormal();
    const FVector SafeDir = (LightRayDir.SizeSquared() > 1e-6f) ? LightRayDir : FVector(0.0f, 0.0f, -1.0f);
    const FVector UpHint = (std::abs(FVector::DotProduct(SafeDir, FVector::UpVector())) > 0.96f)
        ? FVector(0.0f, 1.0f, 0.0f)
        : FVector::UpVector();

    const FMatrix LightOriginView = FMatrix::LookAtLH(FVector::ZeroVector(), SafeDir, UpHint);
    const FVector CamLS = LightOriginView.TransformPosition(View.CameraPosition);
    const float PageWorld = (2.0f * HalfExtent) / static_cast<float>(std::max(1u, InVirtualPageDim));
    const int32 PageX = static_cast<int32>(std::floor(CamLS.X / PageWorld));
    const int32 PageY = static_cast<int32>(std::floor(CamLS.Y / PageWorld));
    if (OutSnappedPageOrigin)
    {
        *OutSnappedPageOrigin = { PageX, PageY };
    }
    const float SnapX = (static_cast<float>(PageX) + 0.5f) * PageWorld;
    const float SnapY = (static_cast<float>(PageY) + 0.5f) * PageWorld;
    const FVector SnappedCenter = LightOriginView.Inverted().TransformPosition(FVector(SnapX, SnapY, CamLS.Z));

    const float DepthBack = std::max(HalfExtent * 2.0f, 8000.0f);
    const FVector EyePos = SnappedCenter - SafeDir * DepthBack;
    const FMatrix LightView = FMatrix::LookAtLH(EyePos, SnappedCenter, UpHint);
    const FMatrix LightProj = FMatrix::OrthoReversedZ(-HalfExtent, HalfExtent, -HalfExtent, HalfExtent, 10.0f, DepthBack * 2.0f);
    return LightProj * LightView;
}

void FVirtualShadowMapPass::ResetHistoryResources()
{
    bPageTablePrimed = false;
    CachedVSMHalfExtent = 0.0f;
}

bool FVirtualShadowMapPass::Initialize(FDynamicRHI& RHI)
{
    auto& SCM = FShaderCompilerManager::Get();
    SCM.InitializeDefaultMappings();

    auto LoadCS = [&](const char* Path, const char* Entry, const char* Name) -> FRHIComputePipelineStateRef
    {
        auto Out = SCM.CompileShader({ Path, Entry, EShaderFrequency::Compute });
        if (!Out.bSuccess) return nullptr;
        auto Sh = RHI.CreateShader(EShaderFrequency::Compute, Out.SpirvBytes, Entry, Name);
        return Sh ? RHI.CreateComputePipelineState(Sh, Name) : nullptr;
    };

    MarkEarlyHiZPagesPSO      = LoadCS("/Features/Shadows/VSMPageMarkAndAlloc.usf",  "MarkEarlyVSMPagesFromHiZCS",      "VSM_AsyncEarlyHiZMarkPSO");
    MarkPagesPSO              = LoadCS("/Features/Shadows/VSMPageMarkAndAlloc.usf",  "MarkNeededVSMPagesCS",            "VSM_MarkPagesPSO");
    AllocPagesPSO             = LoadCS("/Features/Shadows/VSMPageMarkAndAlloc.usf",  "AllocatePhysicalVSMPagesCS",      "VSM_AllocPagesPSO");
    BuildDirtyClearArgsPSO    = LoadCS("/Features/Shadows/VSMPageMarkAndAlloc.usf",  "BuildDirtyClearArgsCS",           "VSM_BuildDirtyClearArgsPSO");
    ClearDirtyPhysPagesPSO    = LoadCS("/Features/Shadows/VSMPhysicalPageRaster.usf","ClearDirtyVSMPhysicalPagesCS",    "VSM_ClearDirtyPhysPSO");
    ClassifyShadowClustersPSO = LoadCS("/Features/Shadows/VSMPhysicalPageRaster.usf","ClassifyVSMDirtyShadowClustersCS","VSM_ClassifyClustersPSO");
    BuildShadowRasterArgsPSO  = LoadCS("/Features/Shadows/VSMPhysicalPageRaster.usf","BuildVSMPhysicalRasterArgsCS",    "VSM_BuildRasterArgsPSO");
    RasterMicroClustersSWPSO  = LoadCS("/Features/Shadows/VSMPhysicalPageRaster.usf","RasterVSMMicroClustersSWCS",      "VSM_RasterMicroSWPSO");
    ContactShadowPSO          = LoadCS("/Features/Shadows/ScreenSpaceContactShadow.usf", "TraceContactShadowCS",        "VSM_ContactShadowPSO");
    if (!MarkPagesPSO || !AllocPagesPSO || !ContactShadowPSO || !BuildDirtyClearArgsPSO)
    {
        return false;
    }

    NearestClampSampler = RHI.CreateSampler({ ESamplerFilter::Nearest, ESamplerAddressMode::ClampToEdge, 1.0f });
    LinearRepeatSampler = RHI.CreateSampler({ ESamplerFilter::Linear,  ESamplerAddressMode::Repeat,      8.0f });
    const uint64 TableBytes = static_cast<uint64>(VirtualPageDim) * VirtualPageDim * sizeof(FVSMVirtualPageEntryGPU);
    TArray<uint32> ZeroPages(VirtualPageDim * VirtualPageDim, 0u);
    VirtualPageTableBuffer = RHI.CreateBuffer(
        { TableBytes, sizeof(FVSMVirtualPageEntryGPU), EBufferUsageFlags::StorageBuffer | EBufferUsageFlags::TransferDst, "VSM_VirtualPageTable" },
        ZeroPages.data());
    uint32 ZeroCnt[4]{ 0u, 0u, 0u, 0u };
    AllocCounterBuffer = RHI.CreateBuffer(
        { sizeof(ZeroCnt), sizeof(uint32), EBufferUsageFlags::StorageBuffer | EBufferUsageFlags::TransferDst, "VSM_AllocCounter" },
        ZeroCnt);
    DirtyPageListBuffer = RHI.CreateBuffer(
        { static_cast<uint64>(MaxPhysicalPages) * sizeof(uint32), sizeof(uint32),
          EBufferUsageFlags::StorageBuffer | EBufferUsageFlags::TransferDst, "VSM_DirtyPageList" });
    DirtyPageCountBuffer = RHI.CreateBuffer(
        { sizeof(ZeroCnt), sizeof(uint32), EBufferUsageFlags::StorageBuffer | EBufferUsageFlags::TransferDst, "VSM_DirtyPageCount" },
        ZeroCnt);
    DirtyPageClearArgsBuffer = RHI.CreateBuffer(
        { sizeof(FGPUDrawMeshTasksIndirectCommand), sizeof(FGPUDrawMeshTasksIndirectCommand),
          EBufferUsageFlags::StorageBuffer | EBufferUsageFlags::IndirectBuffer, "VSM_DirtyPageClearArgs" });
    for (uint32 s = 0; s < GMaxFramesInFlight; ++s)
    {
        UniformBuffers[s] = RHI.CreateBuffer({
            sizeof(FVSMUniformGPU), 16, EBufferUsageFlags::StorageBuffer | EBufferUsageFlags::CpuVisible,
            FString("VSM_Uniform_") + std::to_string(s)
        });
        AsyncUniformBuffers[s] = RHI.CreateBuffer({
            sizeof(FVSMUniformGPU), 16, EBufferUsageFlags::StorageBuffer | EBufferUsageFlags::CpuVisible,
            FString("VSM_AsyncUniform_") + std::to_string(s)
        });
        RasterUniformBuffers[s] = RHI.CreateBuffer({
            sizeof(FVSMPhysicalPageRasterUniformGPU), 16, EBufferUsageFlags::StorageBuffer | EBufferUsageFlags::CpuVisible,
            FString("VSM_PhysRasterUniform_") + std::to_string(s)
        });
    }
    bPageTablePrimed = false;
    CachedVSMHalfExtent = 0.0f;
    return VirtualPageTableBuffer && AllocCounterBuffer && DirtyPageListBuffer && DirtyPageCountBuffer && DirtyPageClearArgsBuffer && UniformBuffers[0] && AsyncUniformBuffers[0];
}

void FVirtualShadowMapPass::Shutdown()
{
    MarkEarlyHiZPagesPSO.reset();
    MarkPagesPSO.reset();
    LastAsyncEarlyMarkedFrame = UINT64_MAX;
    LastDirtyHandlesFrame = UINT64_MAX;
    FrameEarlyPageTableHandle = {};
    FrameDirtyListHandle = {};
    FrameDirtyCountHandle = {};
    FrameDirtyClearArgsHandle = {};
    AllocPagesPSO.reset();
    BuildDirtyClearArgsPSO.reset();
    ClearDirtyPhysPagesPSO.reset();
    ClassifyShadowClustersPSO.reset();
    BuildShadowRasterArgsPSO.reset();
    RasterMicroClustersSWPSO.reset();
    ContactShadowPSO.reset();
    VirtualPageTableBuffer.reset();
    AllocCounterBuffer.reset();
    DirtyPageListBuffer.reset();
    DirtyPageCountBuffer.reset();
    DirtyPageClearArgsBuffer.reset();
    PhysicalDepthPoolBuffer.reset();
    FramePhysicalPoolHandle = {};
    FrameContactShadowMaskHandle = {};
    bFrameVSMValid = false;
    SWShadowClusterListBuffer.reset();
    SWShadowClusterCountBuffer.reset();
    LargeShadowClusterListBuffer.reset();
    LargeShadowClusterCountBuffer.reset();
    SWShadowDispatchArgsBuffer.reset();
    LargeShadowDrawArgsBuffer.reset();
    ShadowRasterCapacity = 0;
    NearestClampSampler.reset();
    LinearRepeatSampler.reset();
    for (auto& B : UniformBuffers) B.reset();
    for (auto& B : AsyncUniformBuffers) B.reset();
    for (auto& B : RasterUniformBuffers) B.reset();
}

FRDGBufferHandle FVirtualShadowMapPass::EnsureFramePageTableRDG(FRDGBuilder& Builder, uint64 FrameIndex)
{
    if (!VirtualPageTableBuffer)
    {
        return {};
    }
    if (LastAsyncEarlyMarkedFrame == FrameIndex && FrameEarlyPageTableHandle.IsValid())
    {
        return FrameEarlyPageTableHandle;
    }
    FRDGBufferHandle PageTableH = Builder.RegisterExternalBuffer("VSM_PageTable", VirtualPageTableBuffer, ERHIAccess::SRVCompute);
    Builder.QueueBufferExtraction(PageTableH, ERHIAccess::SRVCompute);
    FrameEarlyPageTableHandle = PageTableH;
    LastAsyncEarlyMarkedFrame = FrameIndex;
    return PageTableH;
}

void FVirtualShadowMapPass::AddAsyncEarlyHiZPageMarkToRDG(
    FRDGBuilder& Builder,
    FRDGTextureHandle Phase1HiZHandle,
    const FScene& Scene,
    const FSceneView& View,
    uint64 FrameIndex)
{
    if (!MarkEarlyHiZPagesPSO || !VirtualPageTableBuffer || !Phase1HiZHandle.IsValid())
    {
        FrameEarlyPageTableHandle = {};
        return;
    }

    const uint32 W = static_cast<uint32>(std::max(1, View.ViewportSize.X));
    const uint32 H = static_cast<uint32>(std::max(1, View.ViewportSize.Y));
    const uint32 HalfW = std::max(1u, W / 2u);
    const uint32 HalfH = std::max(1u, H / 2u);
    const uint32 Slot = static_cast<uint32>(FrameIndex % GMaxFramesInFlight);

    float HalfExtentCm = 2000.0f;
    FIntPoint SnappedOrigin{ 0, 0 };
    const FMatrix VSMLightVP = ComputeDirectionalVSMViewProj(Scene, View, VirtualPageDim, HalfExtentCm, &SnappedOrigin);

    FVSMUniformGPU UData{};
    UData.InvViewProj.StoreFrom(View.InvViewProjMatrixUnjittered);
    UData.LightViewProj0.StoreFrom(VSMLightVP);
    UData.ViewProj.StoreFrom(View.ViewProjMatrix);
    UData.CameraPos = { View.CameraPosition.X, View.CameraPosition.Y, View.CameraPosition.Z };
    UData.NearZ = View.NearZ;
    const FVector SunToLight = (-Scene.DirectionalLight.Direction).GetSafeNormal();
    UData.SunDirToLight = { SunToLight.X, SunToLight.Y, SunToLight.Z };
    UData.ContactShadowLengthCm = ContactShadowLengthCm;
    UData.ViewportW = W;
    UData.ViewportH = H;
    UData.VirtualPageDim = VirtualPageDim;
    UData.PhysicalPoolPagesX = PhysicalPoolDimPx / 128u;
    UData.MaxPhysicalPages = MaxPhysicalPages;
    UData.FrameIndex = static_cast<uint32>(FrameIndex);
    UData.DirtyPageListBufIdx  = DirtyPageListBuffer ? DirtyPageListBuffer->GetBindlessIndex() : 0xFFFFFFFFu;
    UData.DirtyPageCountBufIdx = DirtyPageCountBuffer ? DirtyPageCountBuffer->GetBindlessIndex() : 0xFFFFFFFFu;

    FRDGBufferHandle PageTableH = EnsureFramePageTableRDG(Builder, FrameIndex);
    FRHIBufferRef AsyncUBuf = AsyncUniformBuffers[Slot];
    FRDGBufferHandle AsyncUBufH = Builder.RegisterExternalBuffer("VSM_AsyncUniform", AsyncUBuf, ERHIAccess::CopyDst);
    // Fork onto AsyncCompute immediately after Phase 1 Hi-Z completes, running concurrently with Graphics Phase 2!
    FRDGBuilder::FRDGStageScope AsyncScope(Builder, Builder.GetCurrentStage(), ERHIQueueType::AsyncCompute);
    Builder.AddPass(
        "VSM_AsyncEarlyMarkPages_Phase1HiZ",
        { { Phase1HiZHandle, ERHIAccess::SRVCompute } },
        {},
        {},
        { { PageTableH, ERHIAccess::UAVCompute }, { AsyncUBufH, ERHIAccess::CopyDst } },
        [this, AsyncUBuf, UData, Phase1HiZHandle, HalfW, HalfH](FRDGPassExecuteContext& Ctx)
        {
            auto& Cmd = Ctx.RHICmdList;
            Cmd.UpdateBuffer(AsyncUBuf, &UData, sizeof(UData));
            Cmd.RHIMemoryBarrier(ERHIAccess::CopyDst, ERHIAccess::SRVCompute);
            FVSMPagePC PC{};
            PC.VSMUniformBufIdx       = AsyncUBuf->GetBindlessIndex();
            PC.DepthTexIdx            = Ctx.GetTexture(Phase1HiZHandle)->GetBindlessIndex();
            PC.SamplerIdx             = NearestClampSampler->GetBindlessIndex();
            PC.VirtualPageTableUavIdx = VirtualPageTableBuffer->GetBindlessIndex();
            PC.AllocCounterUavIdx     = AllocCounterBuffer ? AllocCounterBuffer->GetBindlessIndex() : UINT32_MAX;
            PC.PhysicalMetaUavIdx     = DirtyPageClearArgsBuffer ? DirtyPageClearArgsBuffer->GetBindlessIndex() : UINT32_MAX;
            Cmd.SetComputePipeline(MarkEarlyHiZPagesPSO);
            Cmd.SetPushConstants(&PC, sizeof(PC));
            Cmd.Dispatch((HalfW + 7u) / 8u, (HalfH + 7u) / 8u, 1u);
        });
}

FRDGTextureHandle FVirtualShadowMapPass::AddContactAndPageManagementToRDG(
    FRDGBuilder& Builder,
    const FGBufferTargets& GBuffer,
    const FScene& Scene,
    const FSceneView& View,
    uint64 FrameIndex)
{
    const uint32 W = static_cast<uint32>(std::max(1, View.ViewportSize.X));
    const uint32 H = static_cast<uint32>(std::max(1, View.ViewportSize.Y));
    FRDGTextureHandle ContactMask = Builder.CreateTexture(
        "ContactShadowMask",
        { W, H, 1, 1, EPixelFormat::R32_SFLOAT, ETextureUsageFlags::Storage | ETextureUsageFlags::Sampled, "ContactShadowMask" });

    if (!MarkPagesPSO || !AllocPagesPSO || !ContactShadowPSO || !VirtualPageTableBuffer)
    {
        return ContactMask;
    }

    const uint32 Slot = static_cast<uint32>(FrameIndex % GMaxFramesInFlight);
    float HalfExtentCm = 2000.0f;
    FIntPoint SnappedOrigin{ 0, 0 };
    const FMatrix VSMLightVP = ComputeDirectionalVSMViewProj(Scene, View, VirtualPageDim, HalfExtentCm, &SnappedOrigin);
    const FVector SunToLight = (-Scene.DirectionalLight.Direction).GetSafeNormal();

    FrameLightViewProj = VSMLightVP;
    FrameHalfExtentCm = HalfExtentCm;
    FrameContactShadowMaskHandle = ContactMask;
    bFrameVSMValid = Scene.DirectionalLight.bEnabled && Scene.DirectionalLight.bCastShadow;

    const bool bOriginShifted = (SnappedOrigin.X != CachedVSMSnappedOrigin.X) || (SnappedOrigin.Y != CachedVSMSnappedOrigin.Y);
    const bool bSunChanged    = (FVector::DotProduct(SunToLight, CachedVSMSunDir) < 0.9999f);
    const bool bExtentChanged = (std::abs(HalfExtentCm - CachedVSMHalfExtent) > CachedVSMHalfExtent * 0.01f + 1.0f);
    const bool bInvalidateCache = (!bPageTablePrimed) || bOriginShifted || bSunChanged || bExtentChanged || View.bResetTemporalHistory;
    if (bInvalidateCache)
    {
        CachedVSMSnappedOrigin = SnappedOrigin;
        CachedVSMSunDir = SunToLight;
        CachedVSMHalfExtent = HalfExtentCm;
        bPageTablePrimed = true;
    }

    FVSMUniformGPU UData{};
    UData.InvViewProj.StoreFrom(View.InvViewProjMatrixUnjittered);
    UData.LightViewProj0.StoreFrom(VSMLightVP);
    UData.ViewProj.StoreFrom(View.ViewProjMatrix);
    UData.CameraPos = { View.CameraPosition.X, View.CameraPosition.Y, View.CameraPosition.Z };
    UData.NearZ = View.NearZ;
    UData.SunDirToLight = { SunToLight.X, SunToLight.Y, SunToLight.Z };
    UData.ContactShadowLengthCm = ContactShadowLengthCm;
    UData.ViewportW = W;
    UData.ViewportH = H;
    UData.VirtualPageDim = VirtualPageDim;
    UData.PhysicalPoolPagesX = PhysicalPoolDimPx / 128u;
    UData.MaxPhysicalPages = MaxPhysicalPages;
    UData.FrameIndex = static_cast<uint32>(FrameIndex);
    UData.DirtyPageListBufIdx  = DirtyPageListBuffer->GetBindlessIndex();
    UData.DirtyPageCountBufIdx = DirtyPageCountBuffer->GetBindlessIndex();

    const bool bReuseEarlyHandle = (LastAsyncEarlyMarkedFrame == FrameIndex) && FrameEarlyPageTableHandle.IsValid();
    FRDGBufferHandle PageTableH = bReuseEarlyHandle
        ? FrameEarlyPageTableHandle
        : Builder.RegisterExternalBuffer("VSM_PageTable", VirtualPageTableBuffer, ERHIAccess::UAVCompute);
    FRDGBufferHandle CounterH   = Builder.RegisterExternalBuffer("VSM_AllocCounter", AllocCounterBuffer, ERHIAccess::UAVCompute);
    const bool bReuseDirtyHandles = (LastDirtyHandlesFrame == FrameIndex) &&
                                    FrameDirtyListHandle.IsValid() &&
                                    FrameDirtyCountHandle.IsValid() &&
                                    FrameDirtyClearArgsHandle.IsValid();
    FRDGBufferHandle DirtyListH = bReuseDirtyHandles
        ? FrameDirtyListHandle
        : Builder.RegisterExternalBuffer("VSM_DirtyPageList", DirtyPageListBuffer, ERHIAccess::UAVCompute);
    FRDGBufferHandle DirtyCntH  = bReuseDirtyHandles
        ? FrameDirtyCountHandle
        : Builder.RegisterExternalBuffer("VSM_DirtyPageCount", DirtyPageCountBuffer, ERHIAccess::UAVCompute);
    FRDGBufferHandle ClearArgsH = bReuseDirtyHandles
        ? FrameDirtyClearArgsHandle
        : Builder.RegisterExternalBuffer("VSM_DirtyPageClearArgs", DirtyPageClearArgsBuffer, ERHIAccess::UAVCompute);
    if (!bReuseEarlyHandle)
    {
        Builder.QueueBufferExtraction(PageTableH, ERHIAccess::SRVCompute);
    }
    if (!bReuseDirtyHandles)
    {
        Builder.QueueBufferExtraction(DirtyListH, ERHIAccess::SRVCompute);
        Builder.QueueBufferExtraction(DirtyCntH, ERHIAccess::SRVCompute);
        Builder.QueueBufferExtraction(ClearArgsH, ERHIAccess::IndirectArgs);
    }
    Builder.QueueBufferExtraction(CounterH, ERHIAccess::UAVCompute);
    FrameEarlyPageTableHandle = PageTableH;
    FrameDirtyListHandle = DirtyListH;
    FrameDirtyCountHandle = DirtyCntH;
    FrameDirtyClearArgsHandle = ClearArgsH;
    LastAsyncEarlyMarkedFrame = FrameIndex;
    LastDirtyHandlesFrame = FrameIndex;

    FRHIBufferRef UBuf = UniformBuffers[Slot];
    FRDGBufferHandle UBufH = Builder.RegisterExternalBuffer("VSM_Uniform", UBuf, ERHIAccess::CopyDst);
    Builder.AddPass(
        "VSM_MarkAndAllocPages",
        { { GBuffer.SceneDepth, ERHIAccess::SRVCompute } },
        {},
        {},
        { { PageTableH, ERHIAccess::UAVCompute }, { CounterH, ERHIAccess::UAVCompute },
          { DirtyListH, ERHIAccess::UAVCompute }, { DirtyCntH, ERHIAccess::UAVCompute },
          { ClearArgsH, ERHIAccess::UAVCompute }, { UBufH, ERHIAccess::CopyDst } },
        [this, UBuf, UData, GBuffer, W, H, bInvalidateCache](FRDGPassExecuteContext& Ctx)
        {
            auto& Cmd = Ctx.RHICmdList;
            Cmd.RHIMemoryBarrier(ERHIAccess::UAVCompute | ERHIAccess::SRVCompute | ERHIAccess::CopyDst, ERHIAccess::CopyDst);
            Cmd.UpdateBuffer(UBuf, &UData, sizeof(UData));
            if (bInvalidateCache)
            {
                const uint64 TableBytes = static_cast<uint64>(VirtualPageDim) * VirtualPageDim * sizeof(FVSMVirtualPageEntryGPU);
                Cmd.FillBuffer(VirtualPageTableBuffer, 0, TableBytes, 0u);
                Cmd.FillBuffer(AllocCounterBuffer, 0, sizeof(uint32), 0u);
            }
            Cmd.FillBuffer(DirtyPageCountBuffer, 0, sizeof(uint32), 0u);
            Cmd.RHIMemoryBarrier(ERHIAccess::CopyDst, ERHIAccess::UAVCompute | ERHIAccess::SRVCompute);

            FVSMPagePC PC{};
            PC.VSMUniformBufIdx       = UBuf->GetBindlessIndex();
            PC.DepthTexIdx            = Ctx.GetTexture(GBuffer.SceneDepth)->GetBindlessIndex();
            PC.SamplerIdx             = NearestClampSampler->GetBindlessIndex();
            PC.VirtualPageTableUavIdx = VirtualPageTableBuffer->GetBindlessIndex();
            PC.AllocCounterUavIdx     = AllocCounterBuffer->GetBindlessIndex();
            PC.PhysicalMetaUavIdx     = DirtyPageClearArgsBuffer->GetBindlessIndex();

            Cmd.SetComputePipeline(MarkPagesPSO);
            Cmd.SetPushConstants(&PC, sizeof(PC));
            Cmd.Dispatch((W + 7u) / 8u, (H + 7u) / 8u, 1u);

            Cmd.RHIMemoryBarrier(ERHIAccess::UAVCompute, ERHIAccess::UAVCompute);
            Cmd.SetComputePipeline(AllocPagesPSO);
            Cmd.SetPushConstants(&PC, sizeof(PC));
            const uint32 TotalPages = VirtualPageDim * VirtualPageDim;
            Cmd.Dispatch((TotalPages + 63u) / 64u, 1u, 1u);

            Cmd.RHIMemoryBarrier(ERHIAccess::UAVCompute, ERHIAccess::UAVCompute);
            Cmd.SetComputePipeline(BuildDirtyClearArgsPSO);
            Cmd.SetPushConstants(&PC, sizeof(PC));
            Cmd.Dispatch(1u, 1u, 1u);
        });

    Builder.AddPass(
        "Shadow_ScreenSpaceContact",
        { { GBuffer.SceneDepth, ERHIAccess::SRVCompute }, { GBuffer.GBufferB, ERHIAccess::SRVCompute } },
        { { ContactMask, ERHIAccess::UAVCompute } },
        { { UBufH, ERHIAccess::SRVCompute } },
        {},
        [this, UBuf, GBuffer, ContactMask, W, H](FRDGPassExecuteContext& Ctx)
        {
            auto& Cmd = Ctx.RHICmdList;
            FContactShadowPC CPC{};
            CPC.VSMUniformBufIdx     = UBuf->GetBindlessIndex();
            CPC.DepthTexIdx          = Ctx.GetTexture(GBuffer.SceneDepth)->GetBindlessIndex();
            CPC.GBufferBIdx          = Ctx.GetTexture(GBuffer.GBufferB)->GetBindlessIndex();
            CPC.SamplerIdx           = NearestClampSampler->GetBindlessIndex();
            CPC.OutContactMaskUavIdx = Ctx.GetTexture(ContactMask)->GetBindlessUAVIndex();
            Cmd.SetComputePipeline(ContactShadowPSO);
            Cmd.SetPushConstants(&CPC, sizeof(CPC));
            Cmd.Dispatch((W + 7u) / 8u, (H + 7u) / 8u, 1u);
        });

    return ContactMask;
}

void FVirtualShadowMapPass::EnsurePhysicalRasterResources(FDynamicRHI& RHI, uint32 RequiredClusters)
{
    const uint32 Cap = std::max(4096u, RequiredClusters);
    if (PhysicalDepthPoolBuffer && SWShadowClusterListBuffer && LargeShadowDrawArgsBuffer && ShadowRasterCapacity >= Cap)
    {
        return;
    }
    ShadowRasterCapacity = std::max(Cap, ShadowRasterCapacity * 2u);
    if (!PhysicalDepthPoolBuffer)
    {
        const uint64 PoolTexels = static_cast<uint64>(PhysicalPoolDimPx) * static_cast<uint64>(PhysicalPoolDimPx);
        PhysicalDepthPoolBuffer = RHI.CreateBuffer({
            PoolTexels * sizeof(uint32), sizeof(uint32),
            EBufferUsageFlags::StorageBuffer | EBufferUsageFlags::TransferDst,
            "VSM_PhysicalDepthPool32"
        });
    }
    SWShadowClusterListBuffer = RHI.CreateBuffer({
        static_cast<uint64>(ShadowRasterCapacity) * sizeof(uint32), sizeof(uint32),
        EBufferUsageFlags::StorageBuffer, "VSM_SWShadowClusterList"
    });
    SWShadowClusterCountBuffer = RHI.CreateBuffer({
        16, 4, EBufferUsageFlags::StorageBuffer | EBufferUsageFlags::TransferDst, "VSM_SWShadowClusterCount"
    });
    LargeShadowClusterListBuffer = RHI.CreateBuffer({
        static_cast<uint64>(ShadowRasterCapacity) * sizeof(FGPUMeshletInstance), sizeof(FGPUMeshletInstance),
        EBufferUsageFlags::StorageBuffer, "VSM_LargeShadowClusterList"
    });
    LargeShadowClusterCountBuffer = RHI.CreateBuffer({
        16, 4, EBufferUsageFlags::StorageBuffer | EBufferUsageFlags::TransferDst, "VSM_LargeShadowClusterCount"
    });
    if (!SWShadowDispatchArgsBuffer)
    {
        SWShadowDispatchArgsBuffer = RHI.CreateBuffer({
            sizeof(FGPUDrawMeshTasksIndirectCommand), sizeof(FGPUDrawMeshTasksIndirectCommand),
            EBufferUsageFlags::StorageBuffer | EBufferUsageFlags::IndirectBuffer, "VSM_SWShadowDispatchArgs"
        });
    }
    if (!LargeShadowDrawArgsBuffer)
    {
        LargeShadowDrawArgsBuffer = RHI.CreateBuffer({
            sizeof(FGPUDrawIndexedIndirectCommand), sizeof(FGPUDrawIndexedIndirectCommand),
            EBufferUsageFlags::StorageBuffer | EBufferUsageFlags::IndirectBuffer, "VSM_LargeShadowDrawArgs"
        });
    }
}

void FVirtualShadowMapPass::AddPhysicalPageRasterToRDG(
    FRDGBuilder& Builder,
    const FGPUScene& GPUScene,
    FRHIBufferRef ShadowClustersBuf,
    FRHIBufferRef ShadowClusterCountBuf,
    FRDGBufferHandle ShadowClustersRDG,
    FRDGBufferHandle ShadowClusterCountRDG,
    const FScene& Scene,
    const FSceneView& View,
    uint64 FrameIndex)
{
    (void)Scene;
    (void)ShadowClustersBuf;
    (void)ShadowClusterCountBuf;
    (void)ShadowClustersRDG;
    (void)ShadowClusterCountRDG;
    if (!GDynamicRHI || !GPUScene.IsValid() || !VirtualPageTableBuffer ||
        !ClearDirtyPhysPagesPSO || !ClassifyShadowClustersPSO ||
        !BuildShadowRasterArgsPSO || !RasterMicroClustersSWPSO ||
        !GPUScene.MeshletInstanceBuffer || !GPUScene.MaterialBuffer ||
        !GPUScene.MeshletUniqueVerticesBuffer || !GPUScene.MeshletLocalTrianglesBuffer)
    {
        return;
    }

    const uint32 MeshletInstCount = GPUScene.GetTotalMeshletInstances();
    if (MeshletInstCount == 0u)
    {
        return;
    }

    EnsurePhysicalRasterResources(*GDynamicRHI, MeshletInstCount);
    if (!PhysicalDepthPoolBuffer)
    {
        return;
    }

    const uint32 Slot = static_cast<uint32>(FrameIndex % GMaxFramesInFlight);
    FRHIBufferRef RasterUBuf = RasterUniformBuffers[Slot];
    if (!RasterUBuf)
    {
        return;
    }

    float HalfExtentCm = 2000.0f;
    const FMatrix VSMLightVP = ComputeDirectionalVSMViewProj(Scene, View, VirtualPageDim, HalfExtentCm);
    FrameLightViewProj = VSMLightVP;
    FrameHalfExtentCm = HalfExtentCm;

    FVSMPhysicalPageRasterUniformGPU RU{};
    RU.LightViewProj0.StoreFrom(VSMLightVP);
    RU.VirtualPageDim          = VirtualPageDim;
    RU.PhysicalPoolPagesX      = PhysicalPoolDimPx / 128u;
    RU.PageTexelSize           = 128u;
    RU.MicroClusterThresholdPx = 512.0f;
    RU.MaxShadowClusters       = MeshletInstCount;
    RU.MaxLargeDrawClusters    = ShadowRasterCapacity;
    RU.FrameIndex              = static_cast<uint32>(FrameIndex);

    FRDGBufferHandle PageTableH   = EnsureFramePageTableRDG(Builder, FrameIndex);
    const bool bReuseDirtyHandles = (LastDirtyHandlesFrame == FrameIndex) &&
                                    FrameDirtyListHandle.IsValid() &&
                                    FrameDirtyCountHandle.IsValid() &&
                                    FrameDirtyClearArgsHandle.IsValid();
    FRDGBufferHandle DirtyListH   = bReuseDirtyHandles
        ? FrameDirtyListHandle
        : Builder.RegisterExternalBuffer("VSM_DirtyPageList", DirtyPageListBuffer, ERHIAccess::SRVCompute);
    FRDGBufferHandle DirtyCntH    = bReuseDirtyHandles
        ? FrameDirtyCountHandle
        : Builder.RegisterExternalBuffer("VSM_DirtyPageCount", DirtyPageCountBuffer, ERHIAccess::SRVCompute);
    FRDGBufferHandle ClearArgsH   = bReuseDirtyHandles
        ? FrameDirtyClearArgsHandle
        : Builder.RegisterExternalBuffer("VSM_DirtyPageClearArgs", DirtyPageClearArgsBuffer, ERHIAccess::IndirectArgs);

    FRDGBufferHandle PhysPoolH    = Builder.RegisterExternalBuffer("VSM_PhysicalDepthPool32", PhysicalDepthPoolBuffer, ERHIAccess::UAVCompute);
    FramePhysicalPoolHandle       = PhysPoolH;
    FRDGBufferHandle SWListH      = Builder.RegisterExternalBuffer("VSM_SWShadowClusterList", SWShadowClusterListBuffer, ERHIAccess::UAVCompute);
    FRDGBufferHandle SWCntH       = Builder.RegisterExternalBuffer("VSM_SWShadowClusterCount", SWShadowClusterCountBuffer, ERHIAccess::UAVCompute);
    FRDGBufferHandle LargeListH   = Builder.RegisterExternalBuffer("VSM_LargeShadowClusterList", LargeShadowClusterListBuffer, ERHIAccess::UAVCompute);
    FRDGBufferHandle LargeCntH    = Builder.RegisterExternalBuffer("VSM_LargeShadowClusterCount", LargeShadowClusterCountBuffer, ERHIAccess::UAVCompute);
    FRDGBufferHandle SWArgsH      = Builder.RegisterExternalBuffer("VSM_SWShadowDispatchArgs", SWShadowDispatchArgsBuffer, ERHIAccess::UAVCompute);
    FRDGBufferHandle LargeArgsH   = Builder.RegisterExternalBuffer("VSM_LargeShadowDrawArgs", LargeShadowDrawArgsBuffer, ERHIAccess::UAVCompute);
    FRDGBufferHandle RasterUBufH  = Builder.RegisterExternalBuffer("VSM_PhysRasterUniform", RasterUBuf, ERHIAccess::CopyDst);
    Builder.QueueBufferExtraction(PhysPoolH,  ERHIAccess::SRVCompute);
    Builder.QueueBufferExtraction(LargeListH, ERHIAccess::SRVGraphics);
    Builder.QueueBufferExtraction(LargeArgsH, ERHIAccess::IndirectArgs);

    TArray<FRDGBufferUsage> Reads = {
        { PageTableH,  ERHIAccess::SRVCompute },
        { DirtyListH,  ERHIAccess::SRVCompute },
        { DirtyCntH,   ERHIAccess::SRVCompute },
        { ClearArgsH,  ERHIAccess::IndirectArgs }
    };
    if (GPUScene.GetInstanceBufferRDG().IsValid())
    {
        Reads.push_back({ GPUScene.GetInstanceBufferRDG(), ERHIAccess::SRVCompute });
    }

    Builder.AddPass(
        "VSM_PhysicalPageIndirectRaster",
        {}, {},
        Reads,
        {
            { PhysPoolH,   ERHIAccess::UAVCompute },
            { SWListH,     ERHIAccess::UAVCompute },
            { SWCntH,      ERHIAccess::UAVCompute },
            { LargeListH,  ERHIAccess::UAVCompute },
            { LargeCntH,   ERHIAccess::UAVCompute },
            { SWArgsH,     ERHIAccess::UAVCompute },
            { LargeArgsH,  ERHIAccess::UAVCompute },
            { RasterUBufH, ERHIAccess::CopyDst }
        },
        [this, &GPUScene, RasterUBuf, RU, MeshletInstCount](FRDGPassExecuteContext& Ctx)
        {
            auto& Cmd = Ctx.RHICmdList;
            Cmd.RHIMemoryBarrier(ERHIAccess::UAVCompute | ERHIAccess::SRVCompute | ERHIAccess::CopyDst, ERHIAccess::CopyDst);
            Cmd.UpdateBuffer(RasterUBuf, &RU, sizeof(RU));
            Cmd.FillBuffer(SWShadowClusterCountBuffer, 0, 4, 0u);
            Cmd.FillBuffer(LargeShadowClusterCountBuffer, 0, 4, 0u);
            Cmd.RHIMemoryBarrier(ERHIAccess::CopyDst, ERHIAccess::UAVCompute | ERHIAccess::SRVCompute);

            FVSMPhysicalRasterPC PC{};
            PC.RasterUniformBufIdx      = RasterUBuf->GetBindlessIndex();
            PC.VSMPageTableBufIdx       = VirtualPageTableBuffer->GetBindlessIndex();
            PC.ShadowClustersBufIdx     = GPUScene.MeshletInstanceBuffer->GetBindlessIndex();
            PC.ShadowClusterCountBufIdx = 0xFFFFFFFFu;
            PC.InstanceBufferIdx        = GPUScene.InstanceBuffer->GetBindlessIndex();
            PC.MeshletBufferIdx         = GPUScene.MeshletBuffer->GetBindlessIndex();
            PC.VertexPoolIdx            = GPUScene.VertexPoolBuffer->GetBindlessIndex();
            PC.UniqueVertBufIdx         = GPUScene.MeshletUniqueVerticesBuffer->GetBindlessIndex();
            PC.LocalTriBufIdx           = GPUScene.MeshletLocalTrianglesBuffer->GetBindlessIndex();
            PC.SWClusterListUavIdx      = SWShadowClusterListBuffer->GetBindlessIndex();
            PC.SWClusterCountUavIdx     = SWShadowClusterCountBuffer->GetBindlessIndex();
            PC.LargeClusterListUavIdx   = LargeShadowClusterListBuffer->GetBindlessIndex();
            PC.LargeClusterCountUavIdx  = LargeShadowClusterCountBuffer->GetBindlessIndex();
            PC.SWDispatchArgsUavIdx     = SWShadowDispatchArgsBuffer->GetBindlessIndex();
            PC.LargeDrawArgsUavIdx      = LargeShadowDrawArgsBuffer->GetBindlessIndex();
            PC.PhysicalDepthPoolUavIdx  = PhysicalDepthPoolBuffer->GetBindlessIndex();
            PC.DirtyPageListBufIdx      = DirtyPageListBuffer->GetBindlessIndex();
            PC.DirtyPageCountBufIdx     = DirtyPageCountBuffer->GetBindlessIndex();
            PC.MaxDirtyPages            = MaxPhysicalPages;
            PC.MaterialBufferIdx        = GPUScene.MaterialBuffer->GetBindlessIndex();
            PC.LinearSamplerIdx         = LinearRepeatSampler ? LinearRepeatSampler->GetBindlessIndex() : 0u;
            PC.Pad0                     = 0u;
            PC.Pad1                     = 0u;
            PC.Pad2                     = 0u;

            // 1. Indirect clear ONLY newly allocated dirty physical 128x128 tiles (<= 1024 tiles instead of 4.19M workgroups)
            Cmd.SetComputePipeline(ClearDirtyPhysPagesPSO);
            Cmd.SetPushConstants(&PC, sizeof(PC));
            Cmd.DispatchIndirect(DirtyPageClearArgsBuffer, 0);

            // 2. Cull directly over GPUScene meshlets against current-frame dirty VSM pages (early-outs on 0 dirty pages)
            Cmd.SetComputePipeline(ClassifyShadowClustersPSO);
            Cmd.SetPushConstants(&PC, sizeof(PC));
            Cmd.Dispatch((MeshletInstCount + 63u) / 64u, 1u, 1u);

            Cmd.RHIMemoryBarrier(ERHIAccess::UAVCompute, ERHIAccess::UAVCompute);

            // 3. Build Indirect Dispatch Args (SW raster) + Indirect Draw Args
            Cmd.SetComputePipeline(BuildShadowRasterArgsPSO);
            Cmd.SetPushConstants(&PC, sizeof(PC));
            Cmd.Dispatch(1u, 1u, 1u);

            Cmd.TransitionBuffer(SWShadowDispatchArgsBuffer, ERHIAccess::UAVCompute, ERHIAccess::IndirectArgs);
            Cmd.RHIMemoryBarrier(ERHIAccess::UAVCompute, ERHIAccess::UAVCompute);

            // 4. Indirect 32-bit atomic max-depth SW rasterization (with alpha-masked discard) into dirty VSM physical pages
            Cmd.SetComputePipeline(RasterMicroClustersSWPSO);
            Cmd.SetPushConstants(&PC, sizeof(PC));
            Cmd.DispatchIndirect(SWShadowDispatchArgsBuffer, 0);

            Cmd.TransitionBuffer(SWShadowDispatchArgsBuffer, ERHIAccess::IndirectArgs, ERHIAccess::UAVCompute);
        });
}
