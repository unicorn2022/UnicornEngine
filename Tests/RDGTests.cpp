#include "CoreMinimal.h"
#include "Logging/LogMacros.h"
#include "RDGBuilder.h"
#include "RDGBlackboard.h"
#include "RenderPass.h"
#include "ShaderCompiler.h"
#include "RenderingThread.h"
#include "Misc/Paths.h"

int main()
{
    FPaths::InitializeRuntimeRoot();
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


    // UE 5.9 RDG: RGBA32F/Mip/Array EstimateTextureBytes + Dual-Queue Timeline Fork-Join & SplitBarrier planning
    {
        FRHITextureDesc RGBA32FDesc{ 512, 512, 1, 3, EPixelFormat::R32G32B32A32_SFLOAT, ETextureUsageFlags::Storage | ETextureUsageFlags::Sampled, "RGBA32F_Mip3", 2 };
        const uint64 EstBytes = FRDGTexturePool::EstimateTextureBytes(RGBA32FDesc);
        check(EstBytes >= 512ull * 512ull * 16ull * 2ull);

        FRDGBuilder Builder(/*Pool=*/nullptr, /*bEnableTimestamps=*/false);
        FRHITextureDesc TDesc{ 256, 256, 1, 1, EPixelFormat::R16G16B16A16_SFLOAT, ETextureUsageFlags::Storage | ETextureUsageFlags::Sampled, "ForkTex" };
        FRDGTextureHandle GfxDepth = Builder.CreateTexture("GfxDepth", TDesc);
        FRDGTextureHandle AsyncGI  = Builder.CreateTexture("AsyncGI", TDesc);
        FRDGTextureHandle MidGfx   = Builder.CreateTexture("MidGfx", TDesc);
        FRDGTextureHandle FinalHDR = Builder.CreateTexture("FinalHDR", TDesc);
        Builder.QueueTextureExtraction(FinalHDR, ERHIAccess::Present);

        {
            FRDGBuilder::FRDGStageScope S0(Builder, "Visibility", ERHIQueueType::Graphics);
            Builder.AddPass("Gfx_ProduceDepth", {}, { { GfxDepth, ERHIAccess::UAVCompute } }, [](FRDGPassExecuteContext&) {});
            Builder.AddPass("Gfx_MidWork", {}, { { MidGfx, ERHIAccess::UAVCompute } }, [](FRDGPassExecuteContext&) {});
        }
        {
            FRDGBuilder::FRDGStageScope S1(Builder, "GlobalIllumination", ERHIQueueType::AsyncCompute);
            Builder.AddPass("Async_ReSTIRGI", { { GfxDepth, ERHIAccess::SRVCompute } }, { { AsyncGI, ERHIAccess::UAVCompute } }, [](FRDGPassExecuteContext&) {});
        }
        {
            FRDGBuilder::FRDGStageScope S2(Builder, "LightingComposite", ERHIQueueType::Graphics);
            Builder.AddPass("Gfx_Composite",
                { { GfxDepth, ERHIAccess::SRVCompute }, { MidGfx, ERHIAccess::SRVCompute }, { AsyncGI, ERHIAccess::SRVCompute } },
                { { FinalHDR, ERHIAccess::UAVCompute } },
                [](FRDGPassExecuteContext&) {});
        }

        Builder.Compile();
        check(Builder.GetCompiledCrossQueueSyncCount() >= 2);
        check(Builder.GetCompiledSplitBarrierCount() >= 1);
        FRHICommandList Cmd;
        Builder.Execute(Cmd);
        check(Builder.GetExecutedPassCount() == 4);
        UNICORN_LOG(LogRDG, Display, "[PASS] UE5.9 RDG RGBA32F/Mip字节估算、SplitBarrier与Graphics/AsyncCompute双队列Fork-Join调度测试");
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
        const FString GraphPath = FPaths::ContentDir() + "/Engine/RenderGraphs/Default.ugraph";
        check(Asset.LoadFromFile(GraphPath));
        check(Asset.GetStageImpl("Visibility") == "GPUDrivenVisibilityPass");
        check(Asset.GetStageImpl("Shadow") == "CascadedShadowPass");
        check(Asset.GetStageImpl("DeferredLighting") == "ClusteredDeferredLightingPass");
        check(Asset.GetStageImpl("GlobalIllumination") == "ReSTIRGIPass");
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

    // 5. Test Linear Arena FRHICommandList steady-state zero-heap-allocation under 10,000 draws
    {
        constexpr uint32 DrawCount = 10000;
        FRHICommandList CmdList;
        uint32 PushPayload[4] = { 1, 2, 3, 4 };
        uint32 UpdatePayload[2] = { 42, 99 };

        // Frame 0: warm up linear arena chunks
        CmdList.BeginFrame(0);
        CmdList.BeginGpuTimestamp("Stress10k");
        for (uint32 i = 0; i < DrawCount; ++i)
        {
            PushPayload[0] = i;
            CmdList.SetPushConstants(PushPayload, sizeof(PushPayload));
            CmdList.DrawIndexed(36, 1, 0, 0, i);
        }
        CmdList.EndGpuTimestamp("Stress10k");
        TUniquePtr<FRHICommandPacket> Packet0 = CmdList.ExtractPacket();
        const uint64 WarmAllocs = Packet0->GetArenaChunkAllocCount();
        const uint32 ExpectedCmds = Packet0->GetCommandCount();
        check(ExpectedCmds == DrawCount * 2 + 2);
        FRHICommandPacketPool::Get().Release(std::move(Packet0));

        // Frame 1: reuse warm packet from pool and verify ZERO new chunk allocations
        CmdList.BeginFrame(1);
        CmdList.BeginGpuTimestamp("Stress10k");
        for (uint32 i = 0; i < DrawCount; ++i)
        {
            PushPayload[0] = i;
            CmdList.SetPushConstants(PushPayload, sizeof(PushPayload));
            CmdList.DrawIndexed(36, 1, 0, 0, i);
        }
        CmdList.EndGpuTimestamp("Stress10k");
        TUniquePtr<FRHICommandPacket> Packet1 = CmdList.ExtractPacket();
        check(Packet1->GetArenaChunkAllocCount() == WarmAllocs);
        check(Packet1->GetCommandCount() == ExpectedCmds);

        // Verify payload roundtrip via ForEachCommand
        uint32 SeenDraws = 0;
        uint32 SeenPush = 0;
        uint32 LastFirstInstance = 0;
        uint32 LastPush0 = 0;
        FString SeenBeginTs;
        Packet1->ForEachCommand([&](ERHICommandType Type, const void* Payload) {
            if (Type == ERHICommandType::DrawIndexed)
            {
                const auto& C = *static_cast<const FRHICmdDrawIndexed*>(Payload);
                check(C.IndexCount == 36);
                LastFirstInstance = C.FirstInstance;
                ++SeenDraws;
            }
            else if (Type == ERHICommandType::SetPushConstants)
            {
                const auto* C = static_cast<const FRHICmdPushConstants*>(Payload);
                check(C->SizeBytes == sizeof(PushPayload));
                LastPush0 = *reinterpret_cast<const uint32*>(C + 1);
                ++SeenPush;
            }
            else if (Type == ERHICommandType::BeginTimestamp)
            {
                const auto* C = static_cast<const FRHICmdTimestamp*>(Payload);
                SeenBeginTs.assign(reinterpret_cast<const char*>(C + 1), C->NameLen);
            }
        });
        check(SeenDraws == DrawCount);
        check(SeenPush == DrawCount);
        check(LastFirstInstance == DrawCount - 1);
        check(LastPush0 == DrawCount - 1);
        check(SeenBeginTs == "Stress10k");
        (void)UpdatePayload;
        FRHICommandPacketPool::Get().Release(std::move(Packet1));
        UNICORN_LOG(LogRDG, Display, "[PASS] Linear Arena FRHICommandList 10,000 Draw 稳态零堆分配压测 (WarmChunks=%llu)",
            static_cast<unsigned long long>(WarmAllocs));
    }

    // 6. Test FRDGBlackboard typed storage, named resources & PublishPin
    {
        struct FSampleBlackboardData { int32 Value = 0; FString Tag; };
        FRDGBlackboard BB;
        auto& Data = BB.GetOrCreate<FSampleBlackboardData>();
        Data.Value = 7;
        Data.Tag = "HelloM10";
        const auto* Found = BB.Find<FSampleBlackboardData>();
        check(Found != nullptr && Found->Value == 7 && Found->Tag == "HelloM10");

        FRDGTextureHandle TexH{ 3 };
        FRDGBufferHandle BufH{ 5 };
        BB.SetTexture("GBufferA", TexH);
        BB.SetBuffer("InstanceBuf", BufH);
        check(BB.GetTexture("GBufferA") == TexH);
        check(BB.GetBuffer("InstanceBuf") == BufH);

        BB.PublishPin("SceneColorHDR", TexH, 4u);
        const auto* Pin = BB.FindPin("SceneColorHDR");
        check(Pin != nullptr && Pin->Texture == TexH && Pin->InspectMode == 4u);
        check(BB.GetPublishedPins().size() == 1);
        UNICORN_LOG(LogRDG, Display, "[PASS] FRDGBlackboard 类型安全存储与引脚发布测试");
    }

    // 7. Test FRDGBuilder::CaptureCompiledGraph() live DAG snapshot
    {
        FRDGBuilder Builder(/*Pool=*/nullptr, /*bEnableTimestamps=*/false);
        FRHITextureDesc TexDesc{ 64, 64, 1, 1, EPixelFormat::R8G8B8A8_UNORM, ETextureUsageFlags::RenderTarget | ETextureUsageFlags::Sampled, "Tex" };
        FRDGTextureHandle A = Builder.CreateTexture("TexA", TexDesc);
        FRDGTextureHandle B = Builder.CreateTexture("TexB", TexDesc);
        FRDGTextureHandle Orphan = Builder.CreateTexture("TexOrphan", TexDesc);
        Builder.QueueTextureExtraction(B, ERHIAccess::Present);

        Builder.AddPass("ProdA", {}, { { A, ERHIAccess::RTV } }, [](FRDGPassExecuteContext&) {});
        Builder.AddPass("DeadX", {}, { { Orphan, ERHIAccess::RTV } }, [](FRDGPassExecuteContext&) {});
        Builder.AddPass("ConsB", { { A, ERHIAccess::SRVGraphics } }, { { B, ERHIAccess::RTV } }, [](FRDGPassExecuteContext&) {});
        Builder.Compile();

        const FRDGCompiledGraphSnapshot Snap = Builder.CaptureCompiledGraph(42);
        check(Snap.FrameIndex == 42);
        check(Snap.ActivePassCount == 2);
        check(Snap.CulledPassCount == 1);
        check(Snap.Passes.size() == 3);
        check(!Snap.Passes[0].bCulled && Snap.Passes[0].WriteResources.size() == 1 && Snap.Passes[0].WriteResources[0] == "TexA");
        check(Snap.Passes[1].bCulled);
        check(!Snap.Passes[2].bCulled && Snap.Passes[2].DependsOnPasses.size() == 1 && Snap.Passes[2].DependsOnPasses[0] == 0);
        check(Snap.Passes[2].ReadResources.size() == 1 && Snap.Passes[2].ReadResources[0] == "TexA");
        check(Snap.Passes[2].WriteResources.size() == 1 && Snap.Passes[2].WriteResources[0] == "TexB");
        UNICORN_LOG(LogRDG, Display, "[PASS] FRDGBuilder::CaptureCompiledGraph() 实时 DAG 快照测试");
    }

    // 8. Test FShaderPermutationKey hash uniqueness and define generation
    {
        FShaderPermutationKey K1, K2, K3;
        K1.SetBool("TRANSMISSIVE_ASSET", true);
        K1.SetValue("SHADING_MODEL", 1);
        K2.SetValue("SHADING_MODEL", 1);
        K2.SetBool("TRANSMISSIVE_ASSET", true);
        K3.SetBool("TRANSMISSIVE_ASSET", false);
        K3.SetValue("SHADING_MODEL", 1);
        check(K1.GetHash() == K2.GetHash());
        check(K1.GetHash() != K3.GetHash());
        check(K1.ToDefines().size() == 2);
        UNICORN_LOG(LogRDG, Display, "[PASS] FShaderPermutationKey 变体哈希与宏定义测试");
    }

    // 9. Test M15 RDG Kahn Topological Sort, Subresource Range, Aliasing Savings, and Pool TTL
    {
        FRDGBuilder::SetAliasingEnabled(true);
        FRDGBuilder Builder(/*Pool=*/nullptr, /*bEnableTimestamps=*/false);
        FRHITextureDesc TexDesc{ 256, 256, 1, 4, EPixelFormat::R8G8B8A8_UNORM, ETextureUsageFlags::RenderTarget | ETextureUsageFlags::Sampled, "AliasTex" };

        FRDGTextureHandle A = Builder.CreateTexture("A", TexDesc);
        FRDGTextureHandle B = Builder.CreateTexture("B", TexDesc);
        FRDGTextureHandle D = Builder.CreateTexture("D", TexDesc);
        FRDGTextureHandle C = Builder.CreateTexture("C", TexDesc);
        Builder.QueueTextureExtraction(C, ERHIAccess::Present);

        // Pass order with explicit subresource ranges on A (mip 0 vs mip 1)
        FRDGTextureSubresourceRange Mip0{ 0, 1, 0, 1 };
        FRDGTextureSubresourceRange Mip1{ 1, 1, 0, 1 };

        Builder.AddPass("P0_WriteA_Mip0", {}, { { A, ERHIAccess::RTV, Mip0 } }, [](FRDGPassExecuteContext&) {});
        Builder.AddPass("P1_ReadA_Mip0_WriteB", { { A, ERHIAccess::SRVGraphics, Mip0 } }, { { B, ERHIAccess::RTV } }, [](FRDGPassExecuteContext&) {});
        Builder.AddPass("P2_ReadB_WriteD",
            { { B, ERHIAccess::SRVGraphics } },
            { { D, ERHIAccess::RTV } },
            [](FRDGPassExecuteContext&) {});
        Builder.AddPass("P3_ReadD_WriteC",
            { { D, ERHIAccess::SRVGraphics } },
            { { C, ERHIAccess::RTV } },
            [](FRDGPassExecuteContext&) {});

        Builder.Compile();
        const auto& Order = Builder.GetExecutionOrder();
        check(Order.size() == 4);
        check(Order[0] == 0 && Order[1] == 1 && Order[2] == 2 && Order[3] == 3);
        check(Builder.GetAliasedSavedBytes() > 0); // A [0,1] and D [2,3] are non-overlapping!

        FRHICommandList CmdList;
        Builder.Execute(CmdList);
        check(Builder.GetExecutedPassCount() == 4);

        // Pool TTL eviction test (no entries without RHI, just verifies API compiles & runs safely)
        FRDGTexturePool Pool;
        Pool.BeginFrame(0);
        check(Pool.SweepExpired(120) == 0);
        Pool.BeginFrame(200);
        check(Pool.SweepExpired(120) == 0);

        // Verify SubresourceRange helper
        FRDGTextureSubresourceRange Whole{};
        check(Whole.IsWholeResource());
        check(!Mip0.IsWholeResource());

        UNICORN_LOG(LogRDG, Display, "[PASS] M15 RDG Kahn 拓扑排序 / Subresource / Aliasing 规划 / TTL 回收测试 (AliasedSaved=%llu B)",
            static_cast<unsigned long long>(Builder.GetAliasedSavedBytes()));

        // Verify aliasing OFF reports 0 saved bytes
        FRDGBuilder::SetAliasingEnabled(false);
        FRDGBuilder BuilderOff(/*Pool=*/nullptr, /*bEnableTimestamps=*/false);
        FRDGTextureHandle A2 = BuilderOff.CreateTexture("A2", TexDesc);
        FRDGTextureHandle B2 = BuilderOff.CreateTexture("B2", TexDesc);
        FRDGTextureHandle D2 = BuilderOff.CreateTexture("D2", TexDesc);
        FRDGTextureHandle C2 = BuilderOff.CreateTexture("C2", TexDesc);
        BuilderOff.QueueTextureExtraction(C2, ERHIAccess::Present);
        BuilderOff.AddPass("P0", {}, { { A2, ERHIAccess::RTV } }, [](FRDGPassExecuteContext&) {});
        BuilderOff.AddPass("P1", { { A2, ERHIAccess::SRVGraphics } }, { { B2, ERHIAccess::RTV } }, [](FRDGPassExecuteContext&) {});
        BuilderOff.AddPass("P2", { { B2, ERHIAccess::SRVGraphics } }, { { D2, ERHIAccess::RTV } }, [](FRDGPassExecuteContext&) {});
        BuilderOff.AddPass("P3", { { D2, ERHIAccess::SRVGraphics } }, { { C2, ERHIAccess::RTV } }, [](FRDGPassExecuteContext&) {});
        BuilderOff.Compile();
        check(BuilderOff.GetAliasedSavedBytes() == 0);
        FRDGBuilder::SetAliasingEnabled(true);
        UNICORN_LOG(LogRDG, Display, "[PASS] M19 RDG Aliasing 开关对照测试 (ON=%llu B, OFF=0 B)",
            static_cast<unsigned long long>(Builder.GetAliasedSavedBytes()));
    }

    // 10. Test M20 FRenderGraphAsset thread-safe concurrent access & SkeletalSkinning-style buffer RDG deps
    {
        FRenderGraphAsset Asset;
        Asset.EnsureStageEntry("GlobalIllumination", "ReSTIRGIPass", 100.0f, 200.0f);
        Asset.EnsureStageEntry("Visibility", "GPUDrivenVisibilityPass", 0.0f, 0.0f);

        std::thread Writer([&]() {
            for (int i = 0; i < 2000; ++i)
            {
                Asset.SetStageImpl("GlobalIllumination", (i % 2 == 0) ? "ReSTIRGIPass" : "SSGIPass");
                Asset.SetStagePos("GlobalIllumination", static_cast<float>(i), 200.0f);
            }
        });
        std::thread Reader([&]() {
            for (int i = 0; i < 2000; ++i)
            {
                auto Snap = Asset.SnapshotStageImpls();
                const auto It = Snap.find("GlobalIllumination");
                check(It != Snap.end() && (It->second == "ReSTIRGIPass" || It->second == "SSGIPass"));
                float X = 0.0f, Y = 0.0f;
                check(Asset.GetStagePos("GlobalIllumination", X, Y));
            }
        });
        Writer.join();
        Reader.join();

        FRDGBuilder Builder(/*Pool=*/nullptr, /*bEnableTimestamps=*/false);
        FRHIBufferDesc VBDesc{ 1024, 32, EBufferUsageFlags::StorageBuffer | EBufferUsageFlags::VertexBuffer, "SkinnedVB" };
        FRHITextureDesc TexDesc{ 64, 64, 1, 1, EPixelFormat::R8G8B8A8_UNORM, ETextureUsageFlags::RenderTarget | ETextureUsageFlags::Sampled, "GBufferA" };
        FRDGBufferHandle SkinnedVB = Builder.CreateBuffer("SkinnedVB_Inst_0", VBDesc);
        FRDGTextureHandle GBufferA = Builder.CreateTexture("GBufferA", TexDesc);
        Builder.QueueTextureExtraction(GBufferA, ERHIAccess::SRVGraphics);

        Builder.AddPass("Skeletal_AssetSkinning_0", {}, {}, {}, { { SkinnedVB, ERHIAccess::UAVCompute } },
            [](FRDGPassExecuteContext&) {}, /*bNeverCull=*/false);
        Builder.AddPass("Skeletal_GBufferDraw", {}, { { GBufferA, ERHIAccess::RTV } }, { { SkinnedVB, ERHIAccess::VertexBuffer } }, {},
            [](FRDGPassExecuteContext&) {}, /*bNeverCull=*/false);

        Builder.Compile();
        check(Builder.GetCulledPassCount() == 0);
        check(Builder.DoesPassDependOn("Skeletal_GBufferDraw", "Skeletal_AssetSkinning_0"));
        UNICORN_LOG(LogRDG, Display, "[PASS] M20 FRenderGraphAsset 并发读写与骨骼蒙皮真 RDG 依赖测试");
    }

    // 11. Test M25-2 FRenderCommandArena FIFO ordering under >256KB chunk overflow
    {
        FRenderCommandArena Arena(4096u); // Small chunk size to trigger rapid multi-chunk rollover
        TArray<uint32> ExecutedOrder;
        ExecutedOrder.reserve(1000u);

        struct FLargePayload
        {
            uint8 Bytes[8192]; // > chunk capacity (4096B)
            uint32 Seq = 0;
        };

        for (uint32 i = 0u; i < 1000u; ++i)
        {
            if ((i & 1u) == 0u)
            {
                FLargePayload Big{};
                Big.Bytes[0] = static_cast<uint8>(i & 0xFFu);
                Big.Seq = i;
                Arena.Emplace("BigRenderFrame", [Big, &ExecutedOrder](FRHICommandListImmediate&) {
                    ExecutedOrder.push_back(Big.Seq);
                });
            }
            else
            {
                Arena.Emplace("SmallFenceSignal", [i, &ExecutedOrder](FRHICommandListImmediate&) {
                    ExecutedOrder.push_back(i);
                });
            }
        }

        check(Arena.GetCommandCount() == 1000u);
        check(Arena.GetChunkCount() > 1u);
        FRHICommandListImmediate Imm;
        Arena.ExecuteAndReset(Imm);
        check(Arena.IsEmpty());
        check(ExecutedOrder.size() == 1000u);
        for (uint32 i = 0u; i < 1000u; ++i)
        {
            checkf(ExecutedOrder[i] == i, "FIFO order violated at %u: got %u", i, ExecutedOrder[i]);
        }

        // Verify high-water chunk reuse on second batch (zero new chunk allocations)
        const size_t WarmChunks = Arena.GetChunkCount();
        ExecutedOrder.clear();
        for (uint32 i = 0u; i < 1000u; ++i)
        {
            if ((i & 1u) == 0u)
            {
                FLargePayload Big{};
                Big.Seq = i;
                Arena.Emplace("BigRenderFrame", [Big, &ExecutedOrder](FRHICommandListImmediate&) {
                    ExecutedOrder.push_back(Big.Seq);
                });
            }
            else
            {
                Arena.Emplace("SmallFenceSignal", [i, &ExecutedOrder](FRHICommandListImmediate&) {
                    ExecutedOrder.push_back(i);
                });
            }
        }
        check(Arena.GetChunkCount() == WarmChunks);
        Arena.ExecuteAndReset(Imm);
        check(ExecutedOrder.size() == 1000u);
        for (uint32 i = 0u; i < 1000u; ++i)
        {
            check(ExecutedOrder[i] == i);
        }
        UNICORN_LOG(LogRDG, Display, "[PASS] M25-2 FRenderCommandArena 多块溢出 1,000 次交替入队 FIFO 严格保序与高水位复用测试 (WarmChunks=%zu)", WarmChunks);
    }

    // 12. Test M36-2 (RDG-02): Transient buffer aliasing & ArrayLayers default/override & pool SweepExpired
    {
        FRDGBuilder::SetAliasingEnabled(true);
        FRDGBuilder Builder(/*Pool=*/nullptr, /*bEnableTimestamps=*/false);
        FRHIBufferDesc BufDesc{ 1024 * 1024, 16, EBufferUsageFlags::StorageBuffer, "TransientAliasedBuf" };
        FRHITextureDesc OutDesc{ 64, 64, 1, 1, EPixelFormat::R8G8B8A8_UNORM, ETextureUsageFlags::RenderTarget | ETextureUsageFlags::Sampled, "Out" };
        check(OutDesc.ArrayLayers == 1u);
        OutDesc.ArrayLayers = 6u;
        check(OutDesc.ArrayLayers == 6u);

        FRDGBufferHandle B0 = Builder.CreateBuffer("B0", BufDesc);
        FRDGBufferHandle B1 = Builder.CreateBuffer("B1", BufDesc);
        FRDGBufferHandle B2 = Builder.CreateBuffer("B2", BufDesc);
        FRDGTextureHandle Out = Builder.CreateTexture("Out", OutDesc);
        Builder.QueueTextureExtraction(Out, ERHIAccess::SRVGraphics);

        Builder.AddPass("BufP0", {}, {}, {}, { { B0, ERHIAccess::UAVCompute } }, [](FRDGPassExecuteContext&) {});
        Builder.AddPass("BufP1", {}, {}, { { B0, ERHIAccess::SRVCompute } }, { { B1, ERHIAccess::UAVCompute } }, [](FRDGPassExecuteContext&) {});
        Builder.AddPass("BufP2", {}, {}, { { B1, ERHIAccess::SRVCompute } }, { { B2, ERHIAccess::UAVCompute } }, [](FRDGPassExecuteContext&) {});
        Builder.AddPass("BufP3", {}, { { Out, ERHIAccess::RTV } }, { { B2, ERHIAccess::SRVCompute } }, {}, [](FRDGPassExecuteContext&) {});
        Builder.Compile();
        check(Builder.GetAliasedSavedBytes() >= 1024 * 1024);

        FRDGBufferPool BufPool;
        BufPool.BeginFrame(0);
        check(BufPool.SweepExpired(120) == 0);
        BufPool.BeginFrame(600);
        check(BufPool.SweepExpired(120) == 0);
        UNICORN_LOG(LogRDG, Display, "[PASS] M36-2 瞬态 FRDGBuffer 区间别名、ArrayLayers 与 Pool SweepExpired 测试 (AliasedSaved=%llu B)",
            static_cast<unsigned long long>(Builder.GetAliasedSavedBytes()));
    }

    // 13. Test M40-1 (PIPE-02): Directed-edge topological sort, cycle detection, and v1->v2 .ugraph auto-migration
    {
        FRenderGraphAsset Graph;
        Graph.Name = "TopoTest";
        Graph.SetEdges({
            { "StageA", "OutA", "StageB", "InB" },
            { "StageB", "OutB", "StageC", "InC" }
        });
        // Reverse input order must be sorted strictly by directed edges
        bool bCycle = false;
        const TArray<FString> Ordered = Graph.ComputeTopologicalStageOrder({ "StageC", "StageB", "StageA" }, &bCycle);
        check(!bCycle);
        check(Ordered.size() == 3);
        check(Ordered[0] == "StageA" && Ordered[1] == "StageB" && Ordered[2] == "StageC");

        // Cycle detection must report honestly without infinite loop
        Graph.SetEdges({
            { "StageA", "Out", "StageB", "In" },
            { "StageB", "Out", "StageA", "In" }
        });
        bool bHasCycle = false;
        const TArray<FString> CycleOrder = Graph.ComputeTopologicalStageOrder({ "StageA", "StageB" }, &bHasCycle);
        check(bHasCycle);
        check(CycleOrder.size() == 2);

        // Legacy v1 .ugraph auto-migration -> v2 + default edges + Save/Load round-trip
        const FString LegacyPath = "temp_m40_legacy_v1.ugraph";
        const FString SavedPath = "temp_m40_saved_v2.ugraph";
        {
            std::ofstream Out(LegacyPath, std::ios::binary);
            Out << "{\n"
                << "  \"GraphVersion\": 1,\n"
                << "  \"Name\": \"LegacyTest\",\n"
                << "  \"Stages\": {\n"
                << "    \"Visibility\": { \"Impl\": \"GPUDrivenVisibilityPass\", \"Pos\": [0, 0] },\n"
                << "    \"DeferredLighting\": { \"Impl\": \"ClusteredDeferredLightingPass\", \"Pos\": [100, 0] }\n"
                << "  }\n"
                << "}\n";
        }
        FRenderGraphAsset Migrated;
        check(Migrated.LoadFromFile(LegacyPath));
        check(Migrated.GraphVersion == 2);
        check(Migrated.HasEdges());
        const size_t MigratedEdgeCount = Migrated.SnapshotEdges().size();
        check(Migrated.SaveToFile(SavedPath));

        FRenderGraphAsset Reloaded;
        check(Reloaded.LoadFromFile(SavedPath));
        check(Reloaded.GraphVersion == 2);
        check(Reloaded.SnapshotEdges().size() == MigratedEdgeCount);

        std::remove(LegacyPath.c_str());
        std::remove(SavedPath.c_str());
        UNICORN_LOG(LogRDG, Display, "[PASS] M40-1 有向边拓扑排序、环路检测与 v1->v2 .ugraph 自动迁移测试 (Edges=%zu)", MigratedEdgeCount);
    }

    // 14. Test M40-2 (SHADER-03): SPIR-V reflection DescriptorSetMask & PushConstantSize validation
    {
        auto& Compiler = FShaderCompilerManager::Get();
        Compiler.InitializeDefaultMappings();
        FShaderCompileRequest Req;
        Req.VirtualPath = "/Features/PostProcess/Bloom.usf";
        Req.EntryPoint = "BloomExtractCS";
        Req.Frequency = EShaderFrequency::Compute;
        const FShaderCompileOutput Out = Compiler.CompileShader(Req);
        check(Out.bSuccess && !Out.SpirvBytes.empty());
        check(Out.Reflection.PushConstantSizeBytes > 0u);
        check((Out.Reflection.DescriptorSetMask & 1u) != 0u);
        check(FShaderCompilerManager::ValidatePushConstantSizeBytes(Out.Reflection, Out.Reflection.PushConstantSizeBytes, "BloomExtractCS"));
        check(!FShaderCompilerManager::ValidatePushConstantSizeBytes(Out.Reflection, Out.Reflection.PushConstantSizeBytes + 16u, "BloomExtractCS_Mismatch"));

        // Exercise Slang in-process API path (zero temp files when slang.dll/libslang.so is available)
        FShaderCompileRequest SlangReq;
        SlangReq.VirtualPath = "/Features/PostProcess/ToneMappingACES.slang";
        SlangReq.EntryPoint = "MainPS";
        SlangReq.Frequency = EShaderFrequency::Pixel;
        const FShaderCompileOutput SlangOut = Compiler.CompileShader(SlangReq);
        check(SlangOut.bSuccess && !SlangOut.SpirvBytes.empty());
        check((SlangOut.Reflection.DescriptorSetMask & 1u) != 0u);
        UNICORN_LOG(LogRDG, Display,
            "[PASS] M40-2 SPIR-V 反射 DescriptorSetMask/PushConstant 校验与 Slang 编译测试 (BloomPC=%uB Sets=0x%x, SlangPC=%uB Sets=0x%x)",
            Out.Reflection.PushConstantSizeBytes, Out.Reflection.DescriptorSetMask,
            SlangOut.Reflection.PushConstantSizeBytes, SlangOut.Reflection.DescriptorSetMask);
    }

    // 15. Test Subresource-Accurate Dependencies, Deferred Aliasing Allocation & Merged Same-Pass Barriers
    {
        FRDGBuilder Builder(/*Pool=*/nullptr, /*bEnableTimestamps=*/false);
        FRHITextureDesc MipDesc{ 128, 128, 1, 4, EPixelFormat::R16G16B16A16_SFLOAT, ETextureUsageFlags::Storage | ETextureUsageFlags::Sampled, "MipPyramid" };
        FRDGTextureHandle Pyr = Builder.CreateTexture("Pyr", MipDesc);
        Builder.QueueTextureExtraction(Pyr, ERHIAccess::SRVCompute);

        FRDGTextureSubresourceRange Mip0{ 0, 1, 0, 1 };
        FRDGTextureSubresourceRange Mip1{ 1, 1, 0, 1 };

        Builder.AddPass("WriteMip0", {}, { { Pyr, ERHIAccess::UAVCompute, Mip0 } }, [](FRDGPassExecuteContext&) {});
        Builder.AddPass("WriteMip1_Independent", {}, { { Pyr, ERHIAccess::UAVCompute, Mip1 } }, [](FRDGPassExecuteContext&) {});
        Builder.AddPass("ReadMip0_WriteMip1", { { Pyr, ERHIAccess::SRVCompute, Mip0 } }, { { Pyr, ERHIAccess::UAVCompute, Mip1 } }, [](FRDGPassExecuteContext&) {});

        Builder.Compile();
        // WriteMip1_Independent touches only Mip1, so it must NOT falsely depend on WriteMip0
        check(!Builder.DoesPassDependOn("WriteMip1_Independent", "WriteMip0"));
        check(Builder.DoesPassDependOn("ReadMip0_WriteMip1", "WriteMip0"));
        check(Builder.DoesPassDependOn("ReadMip0_WriteMip1", "WriteMip1_Independent"));
        check(FRDGBuilder::IsWriteAccess(ERHIAccess::SRVCompute | ERHIAccess::UAVCompute));
        UNICORN_LOG(LogRDG, Display, "[PASS] RDG 子资源级精确依赖追踪与同 Pass 复合访问掩码测试");
    }

    // 16. Test FRDGStageScope, 1:1 ExecutedFrameReport & IRDGPassSnapshotHook ordering
    {
        struct FMockSnapshotHook final : public IRDGPassSnapshotHook
        {
            TArray<FString> Events;
            bool ShouldCapturePass(uint32, const FString& StageId, const FString& PassName) const override
            {
                return StageId == "Visibility" || PassName == "ComputePass";
            }
            void CaptureTexture(FRHICommandList&, const FString& SnapshotKey, const FRHITextureRef&, const FRHITextureDesc&, ERHIAccess& InOutCurrentAccess, bool bIsOutput, bool) override
            {
                Events.push_back(FString(bIsOutput ? "OUT:" : "IN:") + SnapshotKey);
                InOutCurrentAccess = ERHIAccess::SRVGraphics;
            }
        } Hook;

        FRDGBuilder Builder(/*Pool=*/nullptr, /*bEnableTimestamps=*/false);
        Builder.SetPassSnapshotHook(&Hook);

        FRHITextureDesc TD{ 64, 64, 1, 1, EPixelFormat::R8G8B8A8_UNORM, ETextureUsageFlags::RenderTarget | ETextureUsageFlags::Sampled, "Tex" };
        FRDGTextureHandle T0 = Builder.CreateTexture("T0", TD);
        FRDGTextureHandle T1 = Builder.CreateTexture("T1", TD);
        Builder.QueueTextureExtraction(T1, ERHIAccess::Present);

        {
            FRDGBuilder::FRDGStageScope S(Builder, "Visibility");
            Builder.AddPass("RasterPass", {}, { { T0, ERHIAccess::RTV } },
                [](FRDGPassExecuteContext& Ctx)
                {
                    Ctx.RHICmdList.Draw(3);
                });
        }
        {
            FRDGBuilder::FRDGStageScope S(Builder, "Lighting");
            Builder.AddPass("ComputePass", { { T0, ERHIAccess::SRVCompute } }, { { T1, ERHIAccess::UAVCompute } },
                [](FRDGPassExecuteContext& Ctx)
                {
                    Ctx.RHICmdList.Dispatch(1, 1, 1);
                });
        }

        Builder.Compile();
        FRHICommandList Cmd;
        Cmd.BeginFrame(1);
        Builder.Execute(Cmd);

        const FRDGExecutedFrameReport& Report = Builder.GetExecutedFrameReport();
        check(Report.ActivePassCount == 2);
        check(Report.Passes.size() == 2);
        check(Report.Passes[0].StageId == "Visibility");
        check(Report.Passes[0].PassName == "RasterPass");
        check(Report.Passes[0].ExecKind == ERDGPassExecKind::Raster);
        check(Report.Passes[0].DrawCalls == 1);
        check(Report.Passes[1].StageId == "Lighting");
        check(Report.Passes[1].PassName == "ComputePass");
        check(Report.Passes[1].ExecKind == ERDGPassExecKind::Compute);
        check(Report.Passes[1].Dispatches == 1);
        check(Report.Passes[1].Inputs.size() == 1 && Report.Passes[1].Outputs.size() == 1);
        check(Report.Passes[0].TransientBytes > 0 && Report.Passes[1].TransientBytes > 0);
        // Note: without a real GPU RHI creating physical textures, Hook is only called when PhysicalTexture != nullptr;
        // verify ExecutedReport metadata is 100% consistent in headless mode.
        check(Report.Passes[0].PersistentBytes == 0 && Report.Passes[1].PersistentBytes == 0);
        UNICORN_LOG(LogRDG, Display, "[PASS] FRDGStageScope / ExecutedFrameReport 1:1 统计测试");
    }

    UNICORN_LOG(LogRDG, Display, "RDGTests 全部通过！");
    return 0;
}
