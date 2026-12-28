#include "CoreMinimal.h"
#include "Logging/LogMacros.h"
#include "RDGBuilder.h"
#include "RenderPass.h"

int main()
{
    SetCurrentThreadName("RDGTestThread");
    UNICORN_LOG(LogRDG, Display, "开始运行 RDGTests 单元测试...");

    // 1. Test Dead-Pass Culling
    {
        FRDGBuilder Builder(/*Pool=*/nullptr, /*bEnableTimestamps=*/false);
        FRHITextureDesc TexDesc{ 1280, 720, 1, 1, EPixelFormat::R8G8B8A8_UNORM, ETextureUsageFlags::RenderTarget | ETextureUsageFlags::Sampled, "Tmp" };

        FRDGTextureHandle GBuffer = Builder.CreateTexture("GBufferA", TexDesc);
        FRDGTextureHandle Unused = Builder.CreateTexture("UnusedRT", TexDesc);
        FRDGTextureHandle FinalOut = Builder.CreateTexture("FinalOut", TexDesc);
        Builder.QueueTextureExtraction(FinalOut, ERHIAccess::Present);

        bool bRanVis = false, bRanUnused = false, bRanToneMap = false;

        Builder.AddPass("Visibility", {}, { { GBuffer, ERHIAccess::RTV } },
            [&](FRDGPassExecuteContext&) { bRanVis = true; });

        Builder.AddPass("DeadOrphanPass", {}, { { Unused, ERHIAccess::RTV } },
            [&](FRDGPassExecuteContext&) { bRanUnused = true; });

        Builder.AddPass("ToneMap", { { GBuffer, ERHIAccess::SRVGraphics } }, { { FinalOut, ERHIAccess::RTV } },
            [&](FRDGPassExecuteContext&) { bRanToneMap = true; });

        Builder.Compile();
        check(Builder.GetCulledPassCount() == 1);
        check(Builder.WasPassCulled("DeadOrphanPass"));
        check(!Builder.WasPassCulled("Visibility"));
        check(!Builder.WasPassCulled("ToneMap"));

        FRHICommandList CmdList;
        Builder.Execute(CmdList);
        check(bRanVis && bRanToneMap && !bRanUnused);
        check(Builder.GetExecutedPassCount() == 2);
        UNICORN_LOG(LogRDG, Display, "[PASS] FRDGBuilder 死 Pass 裁剪测试");
    }

    // 2. Test Fixed Stage Registry & NullRenderPass & Default.ugraph loading
    {
        auto& Reg = FRenderStageRegistry::Get();
        Reg.Clear();

        FRenderStageSlot VisSlot;
        VisSlot.StageId = "Visibility";
        VisSlot.DisplayName = LOCTEXT("Stage_Visibility", "可见性阶段");
        VisSlot.bAllowNullImplementation = false;
        VisSlot.DefaultPassTypeName = "ForwardVisibilityPass";
        Reg.RegisterStageSlot(VisSlot);
        Reg.RegisterPassImplementation("Visibility", "ForwardVisibilityPass");
        Reg.RegisterPassImplementation("Visibility", "GPUDrivenVisibilityPass");

        const auto* Found = Reg.FindStageSlot("Visibility");
        check(Found != nullptr);
        check(Found->AvailablePassTypeNames.size() == 2);

        FNullRenderPass NullPass("DeferredDecal");
        check(NullPass.GetDesc().bIsNullImplementation);
        const auto Footprint = NullPass.GetMemoryFootprint(FIntPoint(1920, 1080));
        check(Footprint.CpuPersistentBytes == 0 && Footprint.GpuPersistentBytes == 0 && Footprint.GpuTransientEstBytes == 0);

        FRenderGraphAsset Asset;
        const FString GraphPath = FString(UNICORN_SOURCE_DIR) + "/Content/Engine/RenderGraphs/Default.ugraph";
        check(Asset.LoadFromFile(GraphPath));
        check(Asset.GetStageImpl("Visibility") == "GPUDrivenVisibilityPass");
        check(Asset.GetStageImpl("Shadow") == "CascadedShadowPass");
        check(Asset.GetStageImpl("DeferredLighting") == "ClusteredDeferredLightingPass");
        check(Asset.GetStageImpl("GlobalIllumination") == "HybridGIPass");
        check(Asset.GetStageImpl("GIDenoiser") == "SVGFDenoiserPass");
        check(Asset.GetStageImpl("LightingComposite") == "LightingCompositePass");
        check(Asset.GetStageImpl("DeferredDecal") == "DeferredDecalPass");
        check(Asset.GetStageImpl("SkyAndCloud") == "SkyAndCloudPass");
        check(Asset.GetStageImpl("Translucency") == "TranslucencyPass");
        check(Asset.GetStageImpl("ParticleAndBillboard") == "ParticleAndBillboardPass");
        check(Asset.GetStageImpl("SkeletalSkinning") == "SkeletalSkinningPass");
        UNICORN_LOG(LogRDG, Display, "[PASS] FRenderStageRegistry / FNullRenderPass / Default.ugraph 测试");
    }

    // 3. Test UAV-to-UAV barrier detection & Buffer WAR dependency / dead-pass culling
    {
        check(FRDGBuilder::IsWriteAccess(ERHIAccess::UAVCompute));
        check(FRDGBuilder::NeedsBarrier(ERHIAccess::UAVCompute, ERHIAccess::UAVCompute));
        check(FRDGBuilder::NeedsBarrier(ERHIAccess::RTV, ERHIAccess::RTV));
        check(!FRDGBuilder::NeedsBarrier(ERHIAccess::SRVCompute, ERHIAccess::SRVCompute));

        FRDGBuilder Builder(/*Pool=*/nullptr, /*bEnableTimestamps=*/false);
        FRHIBufferDesc BufDesc{ 1024, 16, EBufferUsageFlags::StorageBuffer, "TestBuf" };
        FRHITextureDesc TexDesc{ 64, 64, 1, 1, EPixelFormat::R8G8B8A8_UNORM, ETextureUsageFlags::RenderTarget | ETextureUsageFlags::Sampled, "TestTex" };

        FRDGBufferHandle Buf1 = Builder.CreateBuffer("SharedBuf", BufDesc);
        FRDGBufferHandle OrphanBuf = Builder.CreateBuffer("OrphanBuf", BufDesc);
        FRDGTextureHandle OutTex = Builder.CreateTexture("OutTex", TexDesc);
        Builder.QueueTextureExtraction(OutTex, ERHIAccess::SRVGraphics);
        Builder.QueueBufferExtraction(Buf1, ERHIAccess::SRVCompute);

        bool bA = false, bB = false, bC = false, bOrphan = false;
        Builder.AddPass("PassA_WriteBuf", {}, {}, {}, { { Buf1, ERHIAccess::UAVCompute } },
            [&](FRDGPassExecuteContext&) { bA = true; });
        Builder.AddPass("PassB_ReadBuf", {}, { { OutTex, ERHIAccess::RTV } }, { { Buf1, ERHIAccess::SRVCompute } }, {},
            [&](FRDGPassExecuteContext&) { bB = true; });
        Builder.AddPass("PassC_OverwriteBuf", {}, {}, {}, { { Buf1, ERHIAccess::UAVCompute } },
            [&](FRDGPassExecuteContext&) { bC = true; });
        Builder.AddPass("OrphanBufPass", {}, {}, {}, { { OrphanBuf, ERHIAccess::UAVCompute } },
            [&](FRDGPassExecuteContext&) { bOrphan = true; });

        Builder.Compile();
        check(Builder.GetCulledPassCount() == 1);
        check(Builder.WasPassCulled("OrphanBufPass"));
        check(Builder.DoesPassDependOn("PassB_ReadBuf", "PassA_WriteBuf"));
        check(Builder.DoesPassDependOn("PassC_OverwriteBuf", "PassB_ReadBuf")); // WAR dependency

        FRHICommandList CmdList;
        Builder.Execute(CmdList);
        check(bA && bB && bC && !bOrphan);
        check(Builder.GetExecutedPassCount() == 3);
        UNICORN_LOG(LogRDG, Display, "[PASS] FRDGBuilder UAV-to-UAV 屏障判定、Buffer 追踪与 WAR 依赖测试");
    }

    // 4. Test thread-safe FRenderGraphAsset SnapshotStageImpls
    {
        FRenderGraphAsset Asset;
        Asset.SetStageImpl("GlobalIllumination", "ReSTIRGIPass");
        Asset.SetStageImpl("GIDenoiser", "ReLAXDenoiserPass");
        const auto Snap = Asset.SnapshotStageImpls();
        check(Snap.at("GlobalIllumination") == "ReSTIRGIPass");
        check(Snap.at("GIDenoiser") == "ReLAXDenoiserPass");
        UNICORN_LOG(LogRDG, Display, "[PASS] FRenderGraphAsset 线程安全快照测试");
    }

    UNICORN_LOG(LogRDG, Display, "RDGTests 全部通过！");
    return 0;
}
