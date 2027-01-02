#include "VulkanInternal.h"
#include "Profiling/ThreadTimelineProfiler.h"

namespace
{
    ESpanCategory ClassifyGpuPassName(const FString& PassName)
    {
        if (PassName.find("Copy") != FString::npos || PassName.find("Upload") != FString::npos || PassName.find("Transfer") != FString::npos)
            return ESpanCategory::ResourceTransfer;
        if (PassName.find("Lighting") != FString::npos || PassName.find("GI") != FString::npos ||
            PassName.find("DDGI") != FString::npos || PassName.find("ReSTIR") != FString::npos ||
            PassName.find("SSGI") != FString::npos || PassName.find("SVGF") != FString::npos ||
            PassName.find("ReLAX") != FString::npos || PassName.find("Denoise") != FString::npos)
            return ESpanCategory::LightingGI;
        if (PassName.find("Bloom") != FString::npos || PassName.find("TAA") != FString::npos ||
            PassName.find("ToneMap") != FString::npos || PassName.find("PostProcess") != FString::npos ||
            PassName.find("ImGui") != FString::npos || PassName.find("Sky") != FString::npos)
            return ESpanCategory::PostProcess;
        return ESpanCategory::DrawCompute;
    }

    struct FRHIRecordStats
    {
        FDrawStats Draw{};
        FTransferStats Transfer{};
        uint32 BarrierCount = 0;
    };
}

void FVulkanDynamicRHI::BeginFrame_RHI(uint64 /*FrameNumber*/)
{
    FlushDeferredDeletions(false);
}

void FVulkanDynamicRHI::StartRHIThread()
{
    bStoppingRHI.store(false, std::memory_order_release);
    RHIThread = std::thread([this]() { RHIThreadLoop(); });
}

void FVulkanDynamicRHI::StopRHIThread()
{
    if (!RHIThread.joinable())
    {
        return;
    }
    {
        std::lock_guard Lock(JobMutex);
        bStoppingRHI.store(true, std::memory_order_release);
    }
    JobCv.notify_all();
    FlushCv.notify_all();
    RHIThread.join();
}

void FVulkanDynamicRHI::RHIThreadLoop()
{
    SetCurrentThreadName("RHIThread");
    const uint32 IdHash = static_cast<uint32>(std::hash<std::thread::id>{}(std::this_thread::get_id()));
    RHIThreadIdHash.store(IdHash, std::memory_order_release);
    UNICORN_LOG(LogVulkanRHI, Display, "RHIThread 已启动 (ThreadIdHash=%u)", IdHash);

    while (true)
    {
        FRHIJob Job;
        {
            std::unique_lock Lock(JobMutex);
            JobCv.wait(Lock, [this]() {
                return bStoppingRHI.load(std::memory_order_acquire) || !JobQueue.empty();
            });
            if (bStoppingRHI.load(std::memory_order_acquire) && JobQueue.empty())
            {
                break;
            }
            Job = std::move(JobQueue.front());
            JobQueue.pop();
        }

        ExecuteJob_RHIThread(Job);

        {
            std::lock_guard Lock(JobMutex);
            InFlightJobs.fetch_sub(1, std::memory_order_acq_rel);
        }
        FlushCv.notify_all();
    }
    UNICORN_LOG(LogVulkanRHI, Display, "RHIThread 已安全退出");
}

void FVulkanDynamicRHI::SubmitCommandPacket(TUniquePtr<FRHICommandPacket> Packet, bool bPresent)
{
    if (!Packet)
    {
        return;
    }
    const uint64 FrameNum = Packet->FrameNumber;
    uint64 FallbackBatch = 0;
    {
        bool bHasExplicitFlush = false;
        Packet->ForEachCommand([&](ERHICommandType Type, const void*) {
            if (Type == ERHICommandType::FlushPendingASBuilds) bHasExplicitFlush = true;
        });
        if (!bHasExplicitFlush)
        {
            FallbackBatch = SealPendingASBatch();
        }
    }
    FRHIJob Job{ std::move(Packet), bPresent, FrameNum, FallbackBatch };

    if (bUseRHIThread)
    {
        // Backpressure: cap in-flight jobs queued for RHIThread to GMaxFramesInFlight
        // so RenderThread cannot run thousands of frames ahead of Swapchain Present.
        {
            const bool bNeedWait = (InFlightJobs.load(std::memory_order_acquire) >= GMaxFramesInFlight);
            std::unique_lock Lock(JobMutex);
            if (bNeedWait)
            {
                UNICORN_TIMELINE_SCOPE(FrameNum, EThreadLane::RenderThread, ESpanCategory::SyncWait, "RHI 队列背压等待");
                FlushCv.wait(Lock, [this]() {
                    return InFlightJobs.load(std::memory_order_acquire) < GMaxFramesInFlight ||
                           bStoppingRHI.load(std::memory_order_acquire);
                });
            }
            else
            {
                FlushCv.wait(Lock, [this]() {
                    return InFlightJobs.load(std::memory_order_acquire) < GMaxFramesInFlight ||
                           bStoppingRHI.load(std::memory_order_acquire);
                });
            }
            if (bStoppingRHI.load(std::memory_order_acquire))
            {
                FRHICommandPacketPool::Get().Release(std::move(Job.Packet));
                return;
            }
            Job.AssignedTimelineValue = NextTimelineValue.fetch_add(1, std::memory_order_acq_rel);
            InFlightJobs.fetch_add(1, std::memory_order_acq_rel);
            JobQueue.push(std::move(Job));
        }
        JobCv.notify_one();
    }
    else
    {
        const uint32 IdHash = static_cast<uint32>(std::hash<std::thread::id>{}(std::this_thread::get_id()));
        RHIThreadIdHash.store(IdHash, std::memory_order_release);
        Job.AssignedTimelineValue = NextTimelineValue.fetch_add(1, std::memory_order_acq_rel);
        ExecuteJob_RHIThread(Job);
    }
}

void FVulkanDynamicRHI::FlushRHIThread()
{
    if (!bUseRHIThread)
    {
        return;
    }
    std::unique_lock Lock(JobMutex);
    FlushCv.wait(Lock, [this]() {
        return InFlightJobs.load(std::memory_order_acquire) == 0 && JobQueue.empty();
    });
}

void FVulkanDynamicRHI::SignalSkippedJobTimeline(uint64 SignalVal)
{
    if (SignalVal == 0 || Device == VK_NULL_HANDLE || TimelineSemaphore == VK_NULL_HANDLE || GraphicsQueue == VK_NULL_HANDLE)
    {
        return;
    }
    VkSemaphoreSubmitInfo Sig{};
    Sig.sType = VK_STRUCTURE_TYPE_SEMAPHORE_SUBMIT_INFO;
    Sig.semaphore = TimelineSemaphore;
    Sig.value = SignalVal;
    Sig.stageMask = (VK_PIPELINE_STAGE_2_COLOR_ATTACHMENT_OUTPUT_BIT | VK_PIPELINE_STAGE_2_EARLY_FRAGMENT_TESTS_BIT | VK_PIPELINE_STAGE_2_LATE_FRAGMENT_TESTS_BIT | VK_PIPELINE_STAGE_2_COMPUTE_SHADER_BIT | VK_PIPELINE_STAGE_2_TRANSFER_BIT | (Capabilities.bRayQuery ? VK_PIPELINE_STAGE_2_ACCELERATION_STRUCTURE_BUILD_BIT_KHR : 0ULL));

    VkSubmitInfo2 Sub{};
    Sub.sType = VK_STRUCTURE_TYPE_SUBMIT_INFO_2;
    Sub.signalSemaphoreInfoCount = 1;
    Sub.pSignalSemaphoreInfos = &Sig;

    std::lock_guard QLock(GraphicsQueueMutex);
    vkQueueSubmit2(GraphicsQueue, 1, &Sub, VK_NULL_HANDLE);
}

void FVulkanDynamicRHI::ExecuteJob_RHIThread(FRHIJob& Job)
{
    if (!Viewport || Viewport->Swapchain == VK_NULL_HANDLE)
    {
        SignalSkippedJobTimeline(Job.AssignedTimelineValue);
        FRHICommandPacketPool::Get().Release(std::move(Job.Packet));
        return;
    }

    const uint32 Slot = static_cast<uint32>(Job.FrameNumber % GMaxFramesInFlight);
    auto& Sync = FrameSyncs[Slot];

    const uint64 FrameNum = Job.FrameNumber;
    const EThreadLane ExecLane = bUseRHIThread ? EThreadLane::RHIThread : EThreadLane::RenderThread;

    // Wait for GPU to finish previous use of this frame slot
    if (Sync.SubmittedTimelineValue > 0)
    {
        UNICORN_TIMELINE_SCOPE(FrameNum, ExecLane, ESpanCategory::SyncWait, "Timeline Fence 等待");
        VkSemaphoreWaitInfo WaitInfo{};
        WaitInfo.sType = VK_STRUCTURE_TYPE_SEMAPHORE_WAIT_INFO;
        WaitInfo.semaphoreCount = 1;
        WaitInfo.pSemaphores = &TimelineSemaphore;
        WaitInfo.pValues = &Sync.SubmittedTimelineValue;
        vkWaitSemaphores(Device, &WaitInfo, UINT64_MAX);
        Sync.StagingHead = 0;
        Sync.ASScratchHead = 0;

        // Harvest completed GPU timestamps for this slot
        if (Sync.TimestampQueryPool != VK_NULL_HANDLE)
        {
            uint64 Results[GMaxTimestampQueriesPerFrame]{};
            const uint32 Count = Sync.NextQueryIndex;
            if (Count > 0 && vkGetQueryPoolResults(Device, Sync.TimestampQueryPool, 0, Count,
                Count * sizeof(uint64), Results, sizeof(uint64), VK_QUERY_RESULT_64_BIT) == VK_SUCCESS)
            {
                auto TickToCpuUs = [&](uint64 Tick) -> uint64
                {
                    const int64 DeltaTicks = static_cast<int64>(Tick - Sync.CalibGpuTick);
                    const double DeltaUs = static_cast<double>(DeltaTicks) * static_cast<double>(TimestampPeriodNs) * 0.001;
                    const int64 AbsUs = static_cast<int64>(Sync.CalibCpuUs) + static_cast<int64>(std::llround(DeltaUs));
                    return (AbsUs > 0) ? static_cast<uint64>(AbsUs) : 0ull;
                };

                {
                    std::lock_guard Lock(TimestampMutex);
                    PassGpuTimesMs.clear();
                    for (const auto& Rec : Sync.PendingTimestamps)
                    {
                        if (Rec.EndQuery > Rec.StartQuery && Rec.EndQuery < Count)
                        {
                            const double DeltaNs = static_cast<double>(Results[Rec.EndQuery] - Results[Rec.StartQuery]) * TimestampPeriodNs;
                            PassGpuTimesMs[Rec.PassName] = static_cast<float>(DeltaNs * 1e-6);
                        }
                    }
                    if (Sync.FrameBeginQuery < Count && Sync.FrameEndQuery < Count &&
                        Results[Sync.FrameEndQuery] >= Results[Sync.FrameBeginQuery])
                    {
                        const double TotalNs = static_cast<double>(Results[Sync.FrameEndQuery] - Results[Sync.FrameBeginQuery]) * TimestampPeriodNs;
                        LastFrameGpuTotalMs = static_cast<float>(TotalNs * 1e-6);
                    }
                }

                // Emit true hardware-calibrated GPU timeline spans when VK_KHR/EXT_calibrated_timestamps is active
                if (Sync.bHasCalibration &&
                    Sync.FrameBeginQuery < Count && Sync.FrameEndQuery < Count &&
                    Results[Sync.FrameEndQuery] >= Results[Sync.FrameBeginQuery])
                {
                    const uint64 FrameStartUs = TickToCpuUs(Results[Sync.FrameBeginQuery]);
                    const uint64 FrameEndUs = TickToCpuUs(Results[Sync.FrameEndQuery]);

                    FThreadSpanEvent GpuOuter{};
                    GpuOuter.FrameIndex = Sync.FrameNumber;
                    GpuOuter.Lane = EThreadLane::GPUQueue;
                    GpuOuter.Category = ESpanCategory::DrawCompute;
                    GpuOuter.Depth = 0;
                    GpuOuter.StartUs = FrameStartUs;
                    GpuOuter.EndUs = std::max(FrameEndUs, FrameStartUs);
                    std::snprintf(GpuOuter.Name, sizeof(GpuOuter.Name), "GPU Frame");
                    FThreadTimelineProfiler::Get().RecordSpan(GpuOuter);

                    for (const auto& Rec : Sync.PendingTimestamps)
                    {
                        if (Rec.EndQuery > Rec.StartQuery && Rec.EndQuery < Count)
                        {
                            const uint64 SUs = TickToCpuUs(Results[Rec.StartQuery]);
                            const uint64 EUs = TickToCpuUs(Results[Rec.EndQuery]);
                            if (EUs > SUs)
                            {
                                FThreadSpanEvent Ev{};
                                Ev.FrameIndex = Sync.FrameNumber;
                                Ev.Lane = EThreadLane::GPUQueue;
                                Ev.Category = ClassifyGpuPassName(Rec.PassName);
                                Ev.Depth = 1;
                                Ev.StartUs = SUs;
                                Ev.EndUs = EUs;
                                std::snprintf(Ev.Name, sizeof(Ev.Name), "%s", Rec.PassName.c_str());
                                FThreadTimelineProfiler::Get().RecordSpan(Ev);
                            }
                        }
                    }
                }
            }
            Sync.PendingTimestamps.clear();
            Sync.NextQueryIndex = 0;
            Sync.FrameBeginQuery = UINT32_MAX;
            Sync.FrameEndQuery = UINT32_MAX;
            Sync.bHasCalibration = false;
        }
    }

    FScopedThreadTimelineSpan RHIFrameSpan(FrameNum, ExecLane, ESpanCategory::CommandRecordReplay,
        bUseRHIThread ? "RHIThread Frame" : "RHI Submit", bUseRHIThread ? 0 : 1);

    FlushDeferredDeletions(false);

    uint32 ImageIndex = 0;
    {
        UNICORN_TIMELINE_SCOPE(FrameNum, ExecLane, ESpanCategory::SubmitPresent, "Acquire / 重置命令池");
        if (Job.bPresent)
        {
            if (!Viewport->AcquireNextImage(Sync.ImageAvailableSemaphore, ImageIndex))
            {
                SignalSkippedJobTimeline(Job.AssignedTimelineValue);
                FRHICommandPacketPool::Get().Release(std::move(Job.Packet));
                return;
            }
        }

        const VkResult ResetRes = vkResetCommandPool(Device, Sync.CommandPool, 0);
        if (ResetRes != VK_SUCCESS)
        {
            UNICORN_LOG(LogVulkanRHI, Error, "vkResetCommandPool 失败: VkResult=%d (Frame=%llu, Slot=%u)",
                static_cast<int>(ResetRes), static_cast<unsigned long long>(FrameNum), Slot);
            SignalSkippedJobTimeline(Job.AssignedTimelineValue);
            FRHICommandPacketPool::Get().Release(std::move(Job.Packet));
            return;
        }

        VkCommandBufferBeginInfo BeginInfo{};
        BeginInfo.sType = VK_STRUCTURE_TYPE_COMMAND_BUFFER_BEGIN_INFO;
        BeginInfo.flags = VK_COMMAND_BUFFER_USAGE_ONE_TIME_SUBMIT_BIT;
        const VkResult BeginRes = vkBeginCommandBuffer(Sync.CommandBuffer, &BeginInfo);
        if (BeginRes != VK_SUCCESS)
        {
            UNICORN_LOG(LogVulkanRHI, Error, "vkBeginCommandBuffer 失败: VkResult=%d (Frame=%llu, Slot=%u)",
                static_cast<int>(BeginRes), static_cast<unsigned long long>(FrameNum), Slot);
            SignalSkippedJobTimeline(Job.AssignedTimelineValue);
            FRHICommandPacketPool::Get().Release(std::move(Job.Packet));
            return;
        }

        if (Sync.TimestampQueryPool != VK_NULL_HANDLE)
        {
            vkCmdResetQueryPool(Sync.CommandBuffer, Sync.TimestampQueryPool, 0, GMaxTimestampQueriesPerFrame);
            Sync.NextQueryIndex = 0;
            Sync.PendingTimestamps.clear();
            Sync.FrameBeginQuery = Sync.NextQueryIndex++;
            Sync.FrameEndQuery = UINT32_MAX;
            vkCmdWriteTimestamp2(Sync.CommandBuffer, VK_PIPELINE_STAGE_2_TOP_OF_PIPE_BIT, Sync.TimestampQueryPool, Sync.FrameBeginQuery);
        }

        // M36-3 (RHI-03): When descriptorBindingAccelerationStructureUpdateAfterBind is unavailable,
        // pre-scan and update Set 1 BEFORE the first vkCmdBindDescriptorSets.
        if (Capabilities.bRayQuery && !bASUpdateAfterBind && PerFrameASDescriptorSets[Slot] != VK_NULL_HANDLE)
        {
            bool bUpdatedFirst = false;
            Job.Packet->ForEachCommand([&](ERHICommandType Type, const void* Payload)
            {
                if (!bUpdatedFirst && Type == ERHICommandType::BindTopLevelAS)
                {
                    const auto& C = *static_cast<const FRHICmdBindTopLevelAS*>(Payload);
                    if (C.ASIndex < Job.Packet->KeepAliveAS.size() && Job.Packet->KeepAliveAS[C.ASIndex])
                    {
                        BindTopLevelAS(Job.Packet->KeepAliveAS[C.ASIndex], C.Slot);
                        bUpdatedFirst = true;
                    }
                }
            });
        }

        // Bind global Bindless Descriptor Set (Set 0) and per-frame AS Descriptor Set (Set 1) once
        vkCmdBindDescriptorSets(Sync.CommandBuffer, VK_PIPELINE_BIND_POINT_GRAPHICS, SharedPipelineLayout, 0, 1, &BindlessDescriptorSet, 0, nullptr);
        vkCmdBindDescriptorSets(Sync.CommandBuffer, VK_PIPELINE_BIND_POINT_COMPUTE, SharedPipelineLayout, 0, 1, &BindlessDescriptorSet, 0, nullptr);
        if (Capabilities.bRayQuery && PerFrameASDescriptorSets[Slot] != VK_NULL_HANDLE)
        {
            vkCmdBindDescriptorSets(Sync.CommandBuffer, VK_PIPELINE_BIND_POINT_GRAPHICS, SharedPipelineLayout, 1, 1, &PerFrameASDescriptorSets[Slot], 0, nullptr);
            vkCmdBindDescriptorSets(Sync.CommandBuffer, VK_PIPELINE_BIND_POINT_COMPUTE, SharedPipelineLayout, 1, 1, &PerFrameASDescriptorSets[Slot], 0, nullptr);
        }
    }

    {
        FScopedThreadTimelineSpan RecordSpan(FrameNum, ExecLane, ESpanCategory::CommandRecordReplay, "命令翻译回放", 1);
        FTransferStats XferStats{};
        FDrawStats DrawStats{};
        uint32 BarrierCount = 0;
        bool bPacketFlushesAS = false;
        Job.Packet->ForEachCommand([&](ERHICommandType Type, const void* Payload)
        {
            switch (Type)
            {
            case ERHICommandType::FlushPendingASBuilds:
                bPacketFlushesAS = true;
                break;
            case ERHICommandType::TransitionTexture:
            case ERHICommandType::TransitionBuffer:
            case ERHICommandType::RHIMemoryBarrier:
            case ERHICommandType::BarrierBatch:
                ++BarrierCount;
                break;
            case ERHICommandType::SetGraphicsPipeline:
            case ERHICommandType::SetComputePipeline:
                ++DrawStats.PsoSwitches;
                break;
            case ERHICommandType::Draw:
            {
                const auto& C = *static_cast<const FRHICmdDraw*>(Payload);
                ++DrawStats.DrawCalls;
                DrawStats.Triangles += (static_cast<uint64>(C.VertexCount) / 3) * C.InstanceCount;
                break;
            }
            case ERHICommandType::DrawIndexed:
            {
                const auto& C = *static_cast<const FRHICmdDrawIndexed*>(Payload);
                ++DrawStats.DrawCalls;
                DrawStats.Triangles += (static_cast<uint64>(C.IndexCount) / 3) * C.InstanceCount;
                break;
            }
            case ERHICommandType::DrawIndirect:
            case ERHICommandType::DrawIndexedIndirect:
            case ERHICommandType::DrawIndexedIndirectCount:
            case ERHICommandType::DrawMeshTasksIndirect:
                ++DrawStats.DrawCalls;
                break;
            case ERHICommandType::Dispatch:
            case ERHICommandType::DispatchIndirect:
                ++DrawStats.Dispatches;
                break;
            case ERHICommandType::FillBuffer:
            {
                const auto& C = *static_cast<const FRHICmdFillBuffer*>(Payload);
                ++XferStats.CopyCount;
                ++XferStats.BufferCount;
                XferStats.Bytes += C.SizeBytes;
                break;
            }
            case ERHICommandType::CopyBuffer:
            {
                const auto& C = *static_cast<const FRHICmdCopyBuffer*>(Payload);
                ++XferStats.CopyCount;
                ++XferStats.BufferCount;
                XferStats.Bytes += C.SizeBytes;
                break;
            }
            case ERHICommandType::UpdateBuffer:
            {
                const auto* C = static_cast<const FRHICmdUpdateBuffer*>(Payload);
                ++XferStats.CopyCount;
                ++XferStats.BufferCount;
                XferStats.Bytes += C->SizeBytes;
                break;
            }
            default:
                break;
            }
        });
        if (!bPacketFlushesAS && Job.FallbackASBatchId > 0)
        {
            FlushPendingASBuilds(Sync.CommandBuffer, Sync, Job.FallbackASBatchId);
        }
        RecordCommandPacket(Sync.CommandBuffer, *Job.Packet, Sync, ImageIndex);
        if (Sync.TimestampQueryPool != VK_NULL_HANDLE && Sync.NextQueryIndex < GMaxTimestampQueriesPerFrame)
        {
            Sync.FrameEndQuery = Sync.NextQueryIndex++;
            vkCmdWriteTimestamp2(Sync.CommandBuffer, VK_PIPELINE_STAGE_2_BOTTOM_OF_PIPE_BIT, Sync.TimestampQueryPool, Sync.FrameEndQuery);
        }
        const VkResult EndRes = vkEndCommandBuffer(Sync.CommandBuffer);
        if (EndRes != VK_SUCCESS)
        {
            UNICORN_LOG(LogVulkanRHI, Error, "vkEndCommandBuffer 失败: VkResult=%d (Frame=%llu, Slot=%u)",
                static_cast<int>(EndRes), static_cast<unsigned long long>(FrameNum), Slot);
            SignalSkippedJobTimeline(Job.AssignedTimelineValue);
            FRHICommandPacketPool::Get().Release(std::move(Job.Packet));
            return;
        }
        if (XferStats.CopyCount > 0 && DrawStats.DrawCalls == 0 && DrawStats.Dispatches == 0)
        {
            XferStats.BarrierCount = static_cast<uint16>(std::min<uint32>(BarrierCount, 65535u));
            RecordSpan.SetTransferStats(XferStats);
        }
        else
        {
            RecordSpan.SetDrawStats(DrawStats);
        }
        RecordSpan.Finish();
    }

    const uint64 SignalVal = (Job.AssignedTimelineValue > 0)
        ? Job.AssignedTimelineValue
        : NextTimelineValue.fetch_add(1, std::memory_order_acq_rel);
    Sync.SubmittedTimelineValue = SignalVal;
    Sync.FrameNumber = FrameNum;
    Sync.bHasCalibration = SampleCalibratedTimestamps(Sync.CalibGpuTick, Sync.CalibCpuUs);

    const VkSemaphore RenderFinishedSem = Job.bPresent ? Viewport->GetRenderFinishedSemaphore(ImageIndex) : VK_NULL_HANDLE;

    VkSemaphoreSubmitInfo WaitSem{};
    WaitSem.sType = VK_STRUCTURE_TYPE_SEMAPHORE_SUBMIT_INFO;
    WaitSem.semaphore = Sync.ImageAvailableSemaphore;
    WaitSem.stageMask = VK_PIPELINE_STAGE_2_COLOR_ATTACHMENT_OUTPUT_BIT;

    VkCommandBufferSubmitInfo CmdSub{};
    CmdSub.sType = VK_STRUCTURE_TYPE_COMMAND_BUFFER_SUBMIT_INFO;
    CmdSub.commandBuffer = Sync.CommandBuffer;

    VkSemaphoreSubmitInfo SignalSems[2]{};
    SignalSems[0].sType = VK_STRUCTURE_TYPE_SEMAPHORE_SUBMIT_INFO;
    SignalSems[0].semaphore = TimelineSemaphore;
    SignalSems[0].value = SignalVal;
    SignalSems[0].stageMask = (VK_PIPELINE_STAGE_2_COLOR_ATTACHMENT_OUTPUT_BIT | VK_PIPELINE_STAGE_2_EARLY_FRAGMENT_TESTS_BIT | VK_PIPELINE_STAGE_2_LATE_FRAGMENT_TESTS_BIT | VK_PIPELINE_STAGE_2_COMPUTE_SHADER_BIT | VK_PIPELINE_STAGE_2_TRANSFER_BIT | (Capabilities.bRayQuery ? VK_PIPELINE_STAGE_2_ACCELERATION_STRUCTURE_BUILD_BIT_KHR : 0ULL));

    SignalSems[1].sType = VK_STRUCTURE_TYPE_SEMAPHORE_SUBMIT_INFO;
    SignalSems[1].semaphore = RenderFinishedSem;
    SignalSems[1].stageMask = (VK_PIPELINE_STAGE_2_COLOR_ATTACHMENT_OUTPUT_BIT | VK_PIPELINE_STAGE_2_EARLY_FRAGMENT_TESTS_BIT | VK_PIPELINE_STAGE_2_LATE_FRAGMENT_TESTS_BIT | VK_PIPELINE_STAGE_2_COMPUTE_SHADER_BIT | VK_PIPELINE_STAGE_2_TRANSFER_BIT | (Capabilities.bRayQuery ? VK_PIPELINE_STAGE_2_ACCELERATION_STRUCTURE_BUILD_BIT_KHR : 0ULL));

    VkSubmitInfo2 SubInfo{};
    SubInfo.sType = VK_STRUCTURE_TYPE_SUBMIT_INFO_2;
    SubInfo.waitSemaphoreInfoCount = Job.bPresent ? 1u : 0u;
    SubInfo.pWaitSemaphoreInfos = Job.bPresent ? &WaitSem : nullptr;
    SubInfo.commandBufferInfoCount = 1;
    SubInfo.pCommandBufferInfos = &CmdSub;
    SubInfo.signalSemaphoreInfoCount = Job.bPresent ? 2u : 1u;
    SubInfo.pSignalSemaphoreInfos = SignalSems;

    {
        UNICORN_TIMELINE_SCOPE(FrameNum, ExecLane, ESpanCategory::SubmitPresent, "队列提交与呈现");
        std::lock_guard QueueLock(GraphicsQueueMutex);
        const VkResult SubmitRes = vkQueueSubmit2(GraphicsQueue, 1, &SubInfo, VK_NULL_HANDLE);
        if (SubmitRes != VK_SUCCESS)
        {
            UNICORN_LOG(LogVulkanRHI, Error,
                "vkQueueSubmit2 失败: VkResult=%d | Frame=%llu | Slot=%u | bPresent=%d | ImageIndex=%u | SignalVal=%llu",
                static_cast<int>(SubmitRes),
                static_cast<unsigned long long>(FrameNum),
                Slot,
                Job.bPresent ? 1 : 0,
                ImageIndex,
                static_cast<unsigned long long>(SignalVal));
            Sync.SubmittedTimelineValue = 0;
            if (SubmitRes == VK_ERROR_OUT_OF_DATE_KHR || SubmitRes == VK_ERROR_SURFACE_LOST_KHR)
            {
                if (Viewport)
                {
                    Viewport->bNeedsResize.store(true, std::memory_order_release);
                }
                RHIFrameSpan.Finish();
                FRHICommandPacketPool::Get().Release(std::move(Job.Packet));
                return;
            }
            check(SubmitRes == VK_SUCCESS);
        }

        if (Job.bPresent)
        {
            Viewport->Present(GraphicsQueue, RenderFinishedSem, ImageIndex);
        }
    }

    RHIFrameSpan.Finish();

    // Return warm command packet to pool AFTER submission and timeline increment so
    // any deferred resource destruction triggered by clearing KeepAlive refs uses SignalVal.
    FRHICommandPacketPool::Get().Release(std::move(Job.Packet));

    CompletedFrames.fetch_add(1, std::memory_order_relaxed);
}

void FVulkanDynamicRHI::RecordCommandPacket(VkCommandBuffer Cmd, const FRHICommandPacket& Packet, FFrameSync& Sync, uint32 AcquiredImageIndex)
{
    VkPipelineLayout BoundPipelineLayout = SharedPipelineLayout;
    VkPipelineLayout BoundGfxDescLayout = SharedPipelineLayout;
    VkPipelineLayout BoundCmpDescLayout = SharedPipelineLayout;
    VkShaderStageFlags BoundPushStageFlags = VK_SHADER_STAGE_ALL;
    uint32 BoundPushConstantBytes = GMaxPushConstantSize;
    static std::atomic<bool> bWarnedPushConstantClamp{ false };
    const uint32 AsSlotIdx = static_cast<uint32>(&Sync - &FrameSyncs[0]);

    auto RebindSetsIfNeeded = [&](VkPipelineBindPoint BindPoint, VkPipelineLayout TargetLayout, bool bNeedsSet1, VkPipelineLayout& TrackedLayout)
    {
        if (TrackedLayout == TargetLayout)
        {
            return;
        }
        vkCmdBindDescriptorSets(Cmd, BindPoint, TargetLayout, 0, 1, &BindlessDescriptorSet, 0, nullptr);
        if (bNeedsSet1 && Capabilities.bRayQuery && AsSlotIdx < GMaxFramesInFlight && PerFrameASDescriptorSets[AsSlotIdx] != VK_NULL_HANDLE)
        {
            vkCmdBindDescriptorSets(Cmd, BindPoint, TargetLayout, 1, 1, &PerFrameASDescriptorSets[AsSlotIdx], 0, nullptr);
        }
        TrackedLayout = TargetLayout;
    };

    Packet.ForEachCommand([&](ERHICommandType Type, const void* Payload)
    {
        switch (Type)
        {
        case ERHICommandType::TransitionTexture:
        {
            const auto& C = *static_cast<const FRHICmdTransitionTexture*>(Payload);
            if (!C.Texture) break;
            auto* Tex = static_cast<FVulkanTexture*>(C.Texture);
            if (Tex->bIsSwapchainImage && Viewport)
            {
                Tex = static_cast<FVulkanTexture*>(Viewport->GetBackBufferByIndex(AcquiredImageIndex).get());
                if (!Tex) break;
            }
            const bool bDepth = VulkanInternal::IsDepthFormat(Tex->Desc.Format);
            const VulkanInternal::FBarrierState Src = VulkanInternal::ToBarrierState(C.Before, bDepth, Capabilities.bMeshShader);
            const VulkanInternal::FBarrierState Dst = VulkanInternal::ToBarrierState(C.After, bDepth, Capabilities.bMeshShader);

            VkImageMemoryBarrier2 Barrier{};
            Barrier.sType = VK_STRUCTURE_TYPE_IMAGE_MEMORY_BARRIER_2;
            Barrier.srcStageMask = Src.Stage;
            Barrier.srcAccessMask = Src.Access;
            Barrier.dstStageMask = Dst.Stage;
            Barrier.dstAccessMask = Dst.Access;
            Barrier.oldLayout = (C.bAliasingBarrier || C.Before == ERHIAccess::Unknown || C.Before == ERHIAccess::SwapchainAcquire) ? VK_IMAGE_LAYOUT_UNDEFINED : Src.Layout;
            Barrier.newLayout = Dst.Layout;
            Barrier.image = Tex->Image;
            Barrier.subresourceRange = {
                bDepth ? static_cast<VkImageAspectFlags>(VK_IMAGE_ASPECT_DEPTH_BIT) : static_cast<VkImageAspectFlags>(VK_IMAGE_ASPECT_COLOR_BIT),
                0, std::max(1u, Tex->Desc.MipLevels), 0, std::max(1u, Tex->Desc.ArrayLayers)
            };

            VkDependencyInfo Dep{};
            Dep.sType = VK_STRUCTURE_TYPE_DEPENDENCY_INFO;
            Dep.imageMemoryBarrierCount = 1;
            Dep.pImageMemoryBarriers = &Barrier;
            vkCmdPipelineBarrier2(Cmd, &Dep);
            Tex->CurrentLayout = Dst.Layout;
            break;
        }
        case ERHICommandType::BarrierBatch:
        {
            const auto* C = static_cast<const FRHICmdBarrierBatch*>(Payload);
            const auto* TexEntries = reinterpret_cast<const FRHICmdTexBarrierEntry*>(C + 1);
            const auto* BufEntries = reinterpret_cast<const FRHICmdBufBarrierEntry*>(TexEntries + C->TextureCount);

            TArray<VkImageMemoryBarrier2> ImgBarriers;
            TArray<VkBufferMemoryBarrier2> BufBarriers;
            ImgBarriers.reserve(C->TextureCount);
            BufBarriers.reserve(C->BufferCount);

            for (uint32 i = 0; i < C->TextureCount; ++i)
            {
                const auto& TB = TexEntries[i];
                if (!TB.Texture) continue;
                auto* Tex = static_cast<FVulkanTexture*>(TB.Texture);
                if (Tex->bIsSwapchainImage && Viewport)
                {
                    Tex = static_cast<FVulkanTexture*>(Viewport->GetBackBufferByIndex(AcquiredImageIndex).get());
                    if (!Tex) continue;
                }
                const bool bDepth = VulkanInternal::IsDepthFormat(Tex->Desc.Format);
                const VulkanInternal::FBarrierState Src = (TB.bAliasingBarrier && TB.Before == ERHIAccess::Unknown)
                    ? VulkanInternal::ToAliasingFallbackBarrierState(Capabilities.bMeshShader)
                    : VulkanInternal::ToBarrierState(TB.Before, bDepth, Capabilities.bMeshShader);
                const VulkanInternal::FBarrierState Dst = VulkanInternal::ToBarrierState(TB.After, bDepth, Capabilities.bMeshShader);

                VkImageMemoryBarrier2 B{};
                B.sType = VK_STRUCTURE_TYPE_IMAGE_MEMORY_BARRIER_2;
                B.srcStageMask = Src.Stage;
                B.srcAccessMask = Src.Access;
                B.dstStageMask = Dst.Stage;
                B.dstAccessMask = Dst.Access;
                B.oldLayout = (TB.bAliasingBarrier || TB.Before == ERHIAccess::Unknown || TB.Before == ERHIAccess::SwapchainAcquire) ? VK_IMAGE_LAYOUT_UNDEFINED : Src.Layout;
                B.newLayout = Dst.Layout;
                B.image = Tex->Image;
                const uint32 LevelCount = (TB.MipLevelCount == UINT32_MAX)
                    ? ((Tex->Desc.MipLevels > TB.BaseMipLevel) ? (Tex->Desc.MipLevels - TB.BaseMipLevel) : 1u)
                    : TB.MipLevelCount;
                const uint32 TotalLayers = std::max(1u, Tex->Desc.ArrayLayers);
                const uint32 LayerCount = (TB.ArrayLayerCount == UINT32_MAX)
                    ? ((TotalLayers > TB.BaseArrayLayer) ? (TotalLayers - TB.BaseArrayLayer) : 1u)
                    : TB.ArrayLayerCount;
                B.subresourceRange = {
                    bDepth ? static_cast<VkImageAspectFlags>(VK_IMAGE_ASPECT_DEPTH_BIT) : static_cast<VkImageAspectFlags>(VK_IMAGE_ASPECT_COLOR_BIT),
                    TB.BaseMipLevel, LevelCount, TB.BaseArrayLayer, LayerCount
                };
                ImgBarriers.push_back(B);
                Tex->CurrentLayout = Dst.Layout;
            }

            for (uint32 i = 0; i < C->BufferCount; ++i)
            {
                const auto& BB = BufEntries[i];
                if (!BB.Buffer) continue;
                auto* Buf = static_cast<FVulkanBuffer*>(BB.Buffer);
                const VulkanInternal::FBarrierState Src = (BB.bAliasingBarrier && BB.Before == ERHIAccess::Unknown)
                    ? VulkanInternal::ToAliasingFallbackBarrierState(Capabilities.bMeshShader)
                    : VulkanInternal::ToBarrierState(BB.Before, false, Capabilities.bMeshShader);
                const VulkanInternal::FBarrierState Dst = VulkanInternal::ToBarrierState(BB.After, false, Capabilities.bMeshShader);

                VkBufferMemoryBarrier2 B{};
                B.sType = VK_STRUCTURE_TYPE_BUFFER_MEMORY_BARRIER_2;
                B.srcStageMask = Src.Stage;
                B.srcAccessMask = Src.Access;
                B.dstStageMask = Dst.Stage;
                B.dstAccessMask = Dst.Access;
                B.buffer = Buf->Buffer;
                B.offset = 0;
                B.size = VK_WHOLE_SIZE;
                BufBarriers.push_back(B);
            }

            if (!ImgBarriers.empty() || !BufBarriers.empty())
            {
                VkDependencyInfo Dep{};
                Dep.sType = VK_STRUCTURE_TYPE_DEPENDENCY_INFO;
                Dep.imageMemoryBarrierCount = static_cast<uint32>(ImgBarriers.size());
                Dep.pImageMemoryBarriers = ImgBarriers.empty() ? nullptr : ImgBarriers.data();
                Dep.bufferMemoryBarrierCount = static_cast<uint32>(BufBarriers.size());
                Dep.pBufferMemoryBarriers = BufBarriers.empty() ? nullptr : BufBarriers.data();
                vkCmdPipelineBarrier2(Cmd, &Dep);
            }
            break;
        }
        case ERHICommandType::TransitionBuffer:
        {
            const auto& C = *static_cast<const FRHICmdTransitionBuffer*>(Payload);
            if (!C.Buffer) break;
            auto* Buf = static_cast<FVulkanBuffer*>(C.Buffer);
            const VulkanInternal::FBarrierState Src = VulkanInternal::ToBarrierState(C.Before, false, Capabilities.bMeshShader);
            const VulkanInternal::FBarrierState Dst = VulkanInternal::ToBarrierState(C.After, false, Capabilities.bMeshShader);

            VkBufferMemoryBarrier2 Barrier{};
            Barrier.sType = VK_STRUCTURE_TYPE_BUFFER_MEMORY_BARRIER_2;
            Barrier.srcStageMask = Src.Stage;
            Barrier.srcAccessMask = Src.Access;
            Barrier.dstStageMask = Dst.Stage;
            Barrier.dstAccessMask = Dst.Access;
            Barrier.buffer = Buf->Buffer;
            Barrier.offset = 0;
            Barrier.size = VK_WHOLE_SIZE;

            VkDependencyInfo Dep{};
            Dep.sType = VK_STRUCTURE_TYPE_DEPENDENCY_INFO;
            Dep.bufferMemoryBarrierCount = 1;
            Dep.pBufferMemoryBarriers = &Barrier;
            vkCmdPipelineBarrier2(Cmd, &Dep);
            break;
        }
        case ERHICommandType::RHIMemoryBarrier:
        {
            const auto& C = *static_cast<const FRHICmdMemoryBarrier*>(Payload);
            const VulkanInternal::FBarrierState Src = VulkanInternal::ToBarrierState(C.Before, false, Capabilities.bMeshShader);
            const VulkanInternal::FBarrierState Dst = VulkanInternal::ToBarrierState(C.After, false, Capabilities.bMeshShader);

            VkMemoryBarrier2 Barrier{};
            Barrier.sType = VK_STRUCTURE_TYPE_MEMORY_BARRIER_2;
            Barrier.srcStageMask = Src.Stage;
            Barrier.srcAccessMask = Src.Access;
            Barrier.dstStageMask = Dst.Stage;
            Barrier.dstAccessMask = Dst.Access;

            VkDependencyInfo Dep{};
            Dep.sType = VK_STRUCTURE_TYPE_DEPENDENCY_INFO;
            Dep.memoryBarrierCount = 1;
            Dep.pMemoryBarriers = &Barrier;
            vkCmdPipelineBarrier2(Cmd, &Dep);
            break;
        }
        case ERHICommandType::BeginRendering:
        {
            const auto* C = static_cast<const FRHICmdBeginRendering*>(Payload);
            const auto* Colors = reinterpret_cast<const FRHICmdColorAttachment*>(C + 1);

            TArray<VkRenderingAttachmentInfo> ColorAtts;
            ColorAtts.reserve(C->ColorAttachmentCount);
            for (uint32 i = 0; i < C->ColorAttachmentCount; ++i)
            {
                const auto& CA = Colors[i];
                auto* Tex = static_cast<FVulkanTexture*>(CA.Texture);
                if (Tex->bIsSwapchainImage && Viewport)
                {
                    Tex = static_cast<FVulkanTexture*>(Viewport->GetBackBufferByIndex(AcquiredImageIndex).get());
                }
                VkRenderingAttachmentInfo AI{};
                AI.sType = VK_STRUCTURE_TYPE_RENDERING_ATTACHMENT_INFO;
                AI.imageView = Tex->ImageView;
                AI.imageLayout = VK_IMAGE_LAYOUT_COLOR_ATTACHMENT_OPTIMAL;
                AI.loadOp = VulkanInternal::ToVkLoadOp(CA.LoadOp);
                AI.storeOp = VulkanInternal::ToVkStoreOp(CA.StoreOp);
                if (Tex->Desc.Format == EPixelFormat::R32_UINT)
                {
                    AI.clearValue.color.uint32[0] = 0;
                    AI.clearValue.color.uint32[1] = 0;
                    AI.clearValue.color.uint32[2] = 0;
                    AI.clearValue.color.uint32[3] = 0;
                }
                else
                {
                    AI.clearValue.color = { { CA.ClearColor.R, CA.ClearColor.G, CA.ClearColor.B, CA.ClearColor.A } };
                }
                ColorAtts.push_back(AI);
            }

            VkRenderingAttachmentInfo DepthAtt{};
            const bool bHasDepth = (C->DepthTexture != nullptr);
            if (bHasDepth)
            {
                auto* DTex = static_cast<FVulkanTexture*>(C->DepthTexture);
                DepthAtt.sType = VK_STRUCTURE_TYPE_RENDERING_ATTACHMENT_INFO;
                DepthAtt.imageView = DTex->ImageView;
                DepthAtt.imageLayout = VK_IMAGE_LAYOUT_DEPTH_STENCIL_ATTACHMENT_OPTIMAL;
                DepthAtt.loadOp = VulkanInternal::ToVkLoadOp(C->DepthLoadOp);
                DepthAtt.storeOp = VulkanInternal::ToVkStoreOp(C->DepthStoreOp);
                DepthAtt.clearValue.depthStencil = { C->ClearDepth, 0 };
            }

            VkRenderingInfo RI{};
            RI.sType = VK_STRUCTURE_TYPE_RENDERING_INFO;
            RI.renderArea = { { 0, 0 }, { static_cast<uint32>(C->RenderArea.X), static_cast<uint32>(C->RenderArea.Y) } };
            RI.layerCount = 1;
            RI.colorAttachmentCount = static_cast<uint32>(ColorAtts.size());
            RI.pColorAttachments = ColorAtts.data();
            RI.pDepthAttachment = bHasDepth ? &DepthAtt : nullptr;
            vkCmdBeginRendering(Cmd, &RI);
            break;
        }
        case ERHICommandType::EndRendering:
            vkCmdEndRendering(Cmd);
            break;
        case ERHICommandType::SetViewport:
        {
            const auto& C = *static_cast<const FRHICmdViewport*>(Payload);
            VkViewport VP{ C.X, C.Y, C.Width, C.Height, C.MinDepth, C.MaxDepth };
            vkCmdSetViewport(Cmd, 0, 1, &VP);
            break;
        }
        case ERHICommandType::SetScissor:
        {
            const auto& C = *static_cast<const FRHICmdScissor*>(Payload);
            VkRect2D Sc{ { C.X, C.Y }, { C.Width, C.Height } };
            vkCmdSetScissor(Cmd, 0, 1, &Sc);
            break;
        }
        case ERHICommandType::SetGraphicsPipeline:
        {
            const auto& C = *static_cast<const FRHICmdGraphicsPipeline*>(Payload);
            auto* PSO = static_cast<FVulkanGraphicsPipelineState*>(C.Pipeline);
            vkCmdBindPipeline(Cmd, VK_PIPELINE_BIND_POINT_GRAPHICS, PSO->Pipeline);
            BoundPipelineLayout = (PSO->PipelineLayout != VK_NULL_HANDLE) ? PSO->PipelineLayout : SharedPipelineLayout;
            BoundPushStageFlags = PSO->PushConstantStageFlags;
            BoundPushConstantBytes = PSO->PushConstantSizeBytes;
            const bool bNeedsSet1 = (BoundPipelineLayout == SharedPipelineLayout) ||
                ((PSO->Desc.VertexShader && (PSO->Desc.VertexShader->GetReflectedDescriptorSetMask() & 2u)) ||
                 (PSO->Desc.MeshShader && (PSO->Desc.MeshShader->GetReflectedDescriptorSetMask() & 2u)) ||
                 (PSO->Desc.TaskShader && (PSO->Desc.TaskShader->GetReflectedDescriptorSetMask() & 2u)) ||
                 (PSO->Desc.PixelShader && (PSO->Desc.PixelShader->GetReflectedDescriptorSetMask() & 2u)));
            RebindSetsIfNeeded(VK_PIPELINE_BIND_POINT_GRAPHICS, BoundPipelineLayout, bNeedsSet1, BoundGfxDescLayout);
            break;
        }
        case ERHICommandType::SetComputePipeline:
        {
            const auto& C = *static_cast<const FRHICmdComputePipeline*>(Payload);
            auto* PSO = static_cast<FVulkanComputePipelineState*>(C.Pipeline);
            vkCmdBindPipeline(Cmd, VK_PIPELINE_BIND_POINT_COMPUTE, PSO->Pipeline);
            BoundPipelineLayout = (PSO->PipelineLayout != VK_NULL_HANDLE) ? PSO->PipelineLayout : SharedPipelineLayout;
            BoundPushStageFlags = PSO->PushConstantStageFlags;
            BoundPushConstantBytes = PSO->PushConstantSizeBytes;
            const bool bNeedsSet1 = (BoundPipelineLayout == SharedPipelineLayout) ||
                (PSO->ComputeShader && (PSO->ComputeShader->GetReflectedDescriptorSetMask() & 2u));
            RebindSetsIfNeeded(VK_PIPELINE_BIND_POINT_COMPUTE, BoundPipelineLayout, bNeedsSet1, BoundCmpDescLayout);
            break;
        }
        case ERHICommandType::SetPushConstants:
        {
            const auto* C = static_cast<const FRHICmdPushConstants*>(Payload);
            if (BoundPushConstantBytes == 0u || BoundPushStageFlags == 0u)
            {
                break;
            }
            if (C->SizeBytes > BoundPushConstantBytes)
            {
                bool Expected = false;
                if (bWarnedPushConstantClamp.compare_exchange_strong(Expected, true))
                {
                    UNICORN_LOG(LogVulkanRHI, Warning,
                        "PushConstant 尺寸 mismatch: 提交 %uB > SPIR-V 反射 %uB，已按反射上限截断",
                        C->SizeBytes, BoundPushConstantBytes);
                }
            }
            const uint32 PushBytes = std::min(C->SizeBytes, BoundPushConstantBytes);
            vkCmdPushConstants(Cmd, BoundPipelineLayout, BoundPushStageFlags, 0, PushBytes, C + 1);
            break;
        }
        case ERHICommandType::BindVertexBuffer:
        {
            const auto& C = *static_cast<const FRHICmdBindVertexBuffer*>(Payload);
            auto* Buf = static_cast<FVulkanBuffer*>(C.Buffer);
            VkDeviceSize Offset = C.Offset;
            vkCmdBindVertexBuffers(Cmd, 0, 1, &Buf->Buffer, &Offset);
            break;
        }
        case ERHICommandType::BindIndexBuffer:
        {
            const auto& C = *static_cast<const FRHICmdBindIndexBuffer*>(Payload);
            auto* Buf = static_cast<FVulkanBuffer*>(C.Buffer);
            vkCmdBindIndexBuffer(Cmd, Buf->Buffer, C.Offset, C.bUInt32 ? VK_INDEX_TYPE_UINT32 : VK_INDEX_TYPE_UINT16);
            break;
        }
        case ERHICommandType::Draw:
        {
            const auto& C = *static_cast<const FRHICmdDraw*>(Payload);
            vkCmdDraw(Cmd, C.VertexCount, C.InstanceCount, C.FirstVertex, C.FirstInstance);
            break;
        }
        case ERHICommandType::DrawIndexed:
        {
            const auto& C = *static_cast<const FRHICmdDrawIndexed*>(Payload);
            vkCmdDrawIndexed(Cmd, C.IndexCount, C.InstanceCount, C.FirstIndex, C.VertexOffset, C.FirstInstance);
            break;
        }
        case ERHICommandType::DrawIndirect:
        {
            const auto& C = *static_cast<const FRHICmdDrawIndirect*>(Payload);
            auto* ArgBuf = static_cast<FVulkanBuffer*>(C.ArgBuffer);
            vkCmdDrawIndirect(Cmd, ArgBuf->Buffer, C.ArgOffset, C.DrawCount, C.Stride);
            break;
        }
        case ERHICommandType::DrawIndexedIndirect:
        {
            const auto& C = *static_cast<const FRHICmdDrawIndirect*>(Payload);
            auto* ArgBuf = static_cast<FVulkanBuffer*>(C.ArgBuffer);
            vkCmdDrawIndexedIndirect(Cmd, ArgBuf->Buffer, C.ArgOffset, C.DrawCount, C.Stride);
            break;
        }
        case ERHICommandType::DrawIndexedIndirectCount:
        {
            const auto& C = *static_cast<const FRHICmdDrawIndexedIndirectCount*>(Payload);
            auto* ArgBuf = static_cast<FVulkanBuffer*>(C.ArgBuffer);
            auto* CntBuf = static_cast<FVulkanBuffer*>(C.CountBuffer);
            vkCmdDrawIndexedIndirectCount(Cmd, ArgBuf->Buffer, C.ArgOffset, CntBuf->Buffer, C.CountOffset, C.MaxDrawCount, C.Stride);
            break;
        }
        case ERHICommandType::DrawMeshTasksIndirect:
        {
#ifdef VK_EXT_mesh_shader
            if (vkCmdDrawMeshTasksIndirectEXT)
            {
                const auto& C = *static_cast<const FRHICmdDrawIndirect*>(Payload);
                auto* ArgBuf = static_cast<FVulkanBuffer*>(C.ArgBuffer);
                vkCmdDrawMeshTasksIndirectEXT(Cmd, ArgBuf->Buffer, C.ArgOffset, C.DrawCount, C.Stride);
            }
#endif
            break;
        }
        case ERHICommandType::Dispatch:
        {
            const auto& C = *static_cast<const FRHICmdDispatch*>(Payload);
            vkCmdDispatch(Cmd, C.GroupCountX, C.GroupCountY, C.GroupCountZ);
            break;
        }
        case ERHICommandType::DispatchIndirect:
        {
            const auto& C = *static_cast<const FRHICmdDispatchIndirect*>(Payload);
            if (C.ArgBuffer)
            {
                auto* Buf = static_cast<FVulkanBuffer*>(C.ArgBuffer);
                if (Buf->Buffer != VK_NULL_HANDLE)
                {
                    vkCmdDispatchIndirect(Cmd, Buf->Buffer, C.ArgOffset);
                }
            }
            break;
        }
        case ERHICommandType::FillBuffer:
        {
            const auto& C = *static_cast<const FRHICmdFillBuffer*>(Payload);
            auto* Buf = static_cast<FVulkanBuffer*>(C.Buffer);
            vkCmdFillBuffer(Cmd, Buf->Buffer, C.Offset, C.SizeBytes == 0 ? VK_WHOLE_SIZE : C.SizeBytes, C.Value);
            break;
        }
        case ERHICommandType::CopyBuffer:
        {
            const auto& C = *static_cast<const FRHICmdCopyBuffer*>(Payload);
            if (C.Src && C.Dst && C.SizeBytes > 0)
            {
                auto* Src = static_cast<FVulkanBuffer*>(C.Src);
                auto* Dst = static_cast<FVulkanBuffer*>(C.Dst);
                VkBufferCopy Region{};
                Region.srcOffset = C.SrcOffset;
                Region.dstOffset = C.DstOffset;
                Region.size = C.SizeBytes;
                vkCmdCopyBuffer(Cmd, Src->Buffer, Dst->Buffer, 1, &Region);
            }
            break;
        }
        case ERHICommandType::UpdateBuffer:
        {
            const auto* C = static_cast<const FRHICmdUpdateBuffer*>(Payload);
            if (!C->Buffer || C->SizeBytes == 0)
            {
                break;
            }
            auto* Dst = static_cast<FVulkanBuffer*>(C->Buffer);
            if (Dst->Buffer == VK_NULL_HANDLE || C->Offset + C->SizeBytes > Dst->SizeBytes)
            {
                break;
            }
            uint64 StagingOffset = 0;
            if (!EnsureFrameStagingSpace(Sync, C->SizeBytes, 16, StagingOffset))
            {
                UNICORN_LOG(LogVulkanRHI, Error, "Staging Ring Buffer 分配失败 (%llu B)", static_cast<unsigned long long>(C->SizeBytes));
                break;
            }
            std::memcpy(static_cast<uint8*>(Sync.StagingMappedPtr) + StagingOffset, C + 1, static_cast<size_t>(C->SizeBytes));
            vmaFlushAllocation(Allocator, Sync.StagingAllocation, StagingOffset, C->SizeBytes);

            // Scope Pre/Post transfer barriers strictly to destination buffer's actual usage flags
            const VulkanInternal::FBarrierState UsageBarrier =
                VulkanInternal::BufferUsageToBarrierState(Dst->Usage, Capabilities.bMeshShader);
            const VkPipelineStageFlags2 NonAllStages = UsageBarrier.Stage;
            const VkAccessFlags2 NonAllReadWrite = UsageBarrier.Access;

            VkBufferMemoryBarrier2 PreBarrier{};
            PreBarrier.sType = VK_STRUCTURE_TYPE_BUFFER_MEMORY_BARRIER_2;
            PreBarrier.srcStageMask = NonAllStages;
            PreBarrier.srcAccessMask = NonAllReadWrite;
            PreBarrier.dstStageMask = VK_PIPELINE_STAGE_2_TRANSFER_BIT;
            PreBarrier.dstAccessMask = VK_ACCESS_2_TRANSFER_WRITE_BIT;
            PreBarrier.buffer = Dst->Buffer;
            PreBarrier.offset = C->Offset;
            PreBarrier.size = C->SizeBytes;

            VkDependencyInfo PreDep{};
            PreDep.sType = VK_STRUCTURE_TYPE_DEPENDENCY_INFO;
            PreDep.bufferMemoryBarrierCount = 1;
            PreDep.pBufferMemoryBarriers = &PreBarrier;
            vkCmdPipelineBarrier2(Cmd, &PreDep);

            VkBufferCopy Region{};
            Region.srcOffset = StagingOffset;
            Region.dstOffset = C->Offset;
            Region.size = C->SizeBytes;
            vkCmdCopyBuffer(Cmd, Sync.StagingBuffer, Dst->Buffer, 1, &Region);

            VkBufferMemoryBarrier2 PostBarrier{};
            PostBarrier.sType = VK_STRUCTURE_TYPE_BUFFER_MEMORY_BARRIER_2;
            PostBarrier.srcStageMask = VK_PIPELINE_STAGE_2_TRANSFER_BIT;
            PostBarrier.srcAccessMask = VK_ACCESS_2_TRANSFER_WRITE_BIT;
            PostBarrier.dstStageMask = NonAllStages;
            PostBarrier.dstAccessMask = NonAllReadWrite;
            PostBarrier.buffer = Dst->Buffer;
            PostBarrier.offset = C->Offset;
            PostBarrier.size = C->SizeBytes;

            VkDependencyInfo PostDep{};
            PostDep.sType = VK_STRUCTURE_TYPE_DEPENDENCY_INFO;
            PostDep.bufferMemoryBarrierCount = 1;
            PostDep.pBufferMemoryBarriers = &PostBarrier;
            vkCmdPipelineBarrier2(Cmd, &PostDep);
            break;
        }
        case ERHICommandType::BeginTimestamp:
            if (Sync.TimestampQueryPool != VK_NULL_HANDLE && Sync.NextQueryIndex + 1 < GMaxTimestampQueriesPerFrame)
            {
                const auto* C = static_cast<const FRHICmdTimestamp*>(Payload);
                const char* Name = reinterpret_cast<const char*>(C + 1);
                const uint32 Q = Sync.NextQueryIndex++;
                vkCmdWriteTimestamp2(Cmd, VK_PIPELINE_STAGE_2_TOP_OF_PIPE_BIT, Sync.TimestampQueryPool, Q);
                Sync.PendingTimestamps.push_back({ FString(Name, C->NameLen), Q, Q });
            }
            break;
        case ERHICommandType::EndTimestamp:
            if (Sync.TimestampQueryPool != VK_NULL_HANDLE && Sync.NextQueryIndex < GMaxTimestampQueriesPerFrame)
            {
                const auto* C = static_cast<const FRHICmdTimestamp*>(Payload);
                const char* Name = reinterpret_cast<const char*>(C + 1);
                const FString PassName(Name, C->NameLen);
                const uint32 Q = Sync.NextQueryIndex++;
                vkCmdWriteTimestamp2(Cmd, VK_PIPELINE_STAGE_2_BOTTOM_OF_PIPE_BIT, Sync.TimestampQueryPool, Q);
                for (auto It = Sync.PendingTimestamps.rbegin(); It != Sync.PendingTimestamps.rend(); ++It)
                {
                    if (It->PassName == PassName && It->EndQuery == It->StartQuery)
                    {
                        It->EndQuery = Q;
                        break;
                    }
                }
            }
            break;
        case ERHICommandType::BindTopLevelAS:
        {
            const auto& C = *static_cast<const FRHICmdBindTopLevelAS*>(Payload);
            if (C.ASIndex < Packet.KeepAliveAS.size() && Packet.KeepAliveAS[C.ASIndex])
            {
                const auto& TargetTLAS = Packet.KeepAliveAS[C.ASIndex];
                const uint32 SafeSlot = C.Slot % GMaxFramesInFlight;
                auto VkTLAS = std::static_pointer_cast<FVulkanAccelerationStructure>(TargetTLAS);
                if (!bASUpdateAfterBind && VkTLAS && VkTLAS->Handle != VK_NULL_HANDLE &&
                    BoundTLASHandles[SafeSlot] != VkTLAS->Handle && ASSetLayout != VK_NULL_HANDLE && ASDescriptorPool != VK_NULL_HANDLE)
                {
                    // On devices without UPDATE_AFTER_BIND, allocate a separate descriptor set instead of
                    // mutating the one already bound to this command buffer.
                    VkDescriptorSet NewASSet = VK_NULL_HANDLE;
                    VkDescriptorSetAllocateInfo AllocInfo{};
                    AllocInfo.sType = VK_STRUCTURE_TYPE_DESCRIPTOR_SET_ALLOCATE_INFO;
                    AllocInfo.descriptorPool = ASDescriptorPool;
                    AllocInfo.descriptorSetCount = 1;
                    AllocInfo.pSetLayouts = &ASSetLayout;
                    if (vkAllocateDescriptorSets(Device, &AllocInfo, &NewASSet) == VK_SUCCESS && NewASSet != VK_NULL_HANDLE)
                    {
                        VkDescriptorSet OldSet = PerFrameASDescriptorSets[SafeSlot];
                        PerFrameASDescriptorSets[SafeSlot] = NewASSet;
                        BindTopLevelAS(TargetTLAS, SafeSlot);
                        vkCmdBindDescriptorSets(Cmd, VK_PIPELINE_BIND_POINT_GRAPHICS, SharedPipelineLayout, 1, 1, &NewASSet, 0, nullptr);
                        vkCmdBindDescriptorSets(Cmd, VK_PIPELINE_BIND_POINT_COMPUTE, SharedPipelineLayout, 1, 1, &NewASSet, 0, nullptr);
                        if (OldSet != VK_NULL_HANDLE)
                        {
                            EnqueueDeferredDeletion([this, OldSet]() {
                                if (ASDescriptorPool != VK_NULL_HANDLE)
                                {
                                    vkFreeDescriptorSets(Device, ASDescriptorPool, 1, &OldSet);
                                }
                            });
                        }
                    }
                    else
                    {
                        UNICORN_LOG(LogVulkanRHI, Warning, "非 UPDATE_AFTER_BIND 设备 mid-command TLAS 切换分配新 DescriptorSet 失败，跳过非法原地更新");
                    }
                }
                else
                {
                    BindTopLevelAS(TargetTLAS, C.Slot);
                }
            }
            break;
        }
        case ERHICommandType::FlushPendingASBuilds:
        {
            const auto& C = *static_cast<const FRHICmdFlushPendingASBuilds*>(Payload);
            FlushPendingASBuilds(Cmd, Sync, C.BatchId);
            break;
        }
        case ERHICommandType::BeginSplitBarrier:
        case ERHICommandType::EndSplitBarrier:
        case ERHICommandType::QueueSignal:
        case ERHICommandType::QueueWait:
            break;
        case ERHICommandType::ExecuteCustomNative:
        {
            const auto& C = *static_cast<const FRHICmdCustomNative*>(Payload);
            if (C.CallbackIndex < Packet.CustomCallbacks.size() && Packet.CustomCallbacks[C.CallbackIndex])
            {
                Packet.CustomCallbacks[C.CallbackIndex](Cmd);
                // Rebind global Bindless Descriptor Set (Set 0) and per-frame AS Set (Set 1) after external usage
                vkCmdBindDescriptorSets(Cmd, VK_PIPELINE_BIND_POINT_GRAPHICS, SharedPipelineLayout, 0, 1, &BindlessDescriptorSet, 0, nullptr);
                vkCmdBindDescriptorSets(Cmd, VK_PIPELINE_BIND_POINT_COMPUTE, SharedPipelineLayout, 0, 1, &BindlessDescriptorSet, 0, nullptr);
                const uint32 AsSlot = static_cast<uint32>(&Sync - &FrameSyncs[0]);
                if (Capabilities.bRayQuery && AsSlot < GMaxFramesInFlight && PerFrameASDescriptorSets[AsSlot] != VK_NULL_HANDLE)
                {
                    vkCmdBindDescriptorSets(Cmd, VK_PIPELINE_BIND_POINT_GRAPHICS, SharedPipelineLayout, 1, 1, &PerFrameASDescriptorSets[AsSlot], 0, nullptr);
                    vkCmdBindDescriptorSets(Cmd, VK_PIPELINE_BIND_POINT_COMPUTE, SharedPipelineLayout, 1, 1, &PerFrameASDescriptorSets[AsSlot], 0, nullptr);
                }
                BoundPipelineLayout = SharedPipelineLayout;
                BoundGfxDescLayout = SharedPipelineLayout;
                BoundCmpDescLayout = SharedPipelineLayout;
            }
            break;
        }
        }
    });
}

float FVulkanDynamicRHI::GetPassGpuTimeMs(FStringView PassName) const
{
    std::lock_guard Lock(TimestampMutex);
    const auto It = PassGpuTimesMs.find(FString(PassName));
    return (It != PassGpuTimesMs.end()) ? It->second : 0.0f;
}

bool FVulkanDynamicRHI::TryGetPassGpuTimeMs(FStringView PassName, float& OutMs) const
{
    std::lock_guard Lock(TimestampMutex);
    const auto It = PassGpuTimesMs.find(FString(PassName));
    if (It == PassGpuTimesMs.end())
    {
        OutMs = 0.0f;
        return false;
    }
    OutMs = It->second;
    return true;
}

float FVulkanDynamicRHI::GetLastFrameGpuTotalMs() const
{
    std::lock_guard Lock(TimestampMutex);
    return LastFrameGpuTotalMs;
}

void FVulkanDynamicRHI::HarvestCompletedTimestampsNow()
{
    // Caller must have called WaitIdle() beforehand so GPU results are ready.
    int BestIdx = -1;
    uint64 BestFrame = 0;
    for (int i = 0; i < static_cast<int>(GMaxFramesInFlight); ++i)
    {
        auto& Sync = FrameSyncs[i];
        if (Sync.TimestampQueryPool != VK_NULL_HANDLE && Sync.NextQueryIndex > 0)
        {
            if (BestIdx < 0 || Sync.FrameNumber >= BestFrame)
            {
                BestIdx = i;
                BestFrame = Sync.FrameNumber;
            }
        }
    }
    if (BestIdx < 0)
    {
        return;
    }

    auto& Sync = FrameSyncs[BestIdx];
    uint64 Results[GMaxTimestampQueriesPerFrame]{};
    const uint32 Count = Sync.NextQueryIndex;
    if (vkGetQueryPoolResults(Device, Sync.TimestampQueryPool, 0, Count,
        Count * sizeof(uint64), Results, sizeof(uint64),
        VK_QUERY_RESULT_64_BIT | VK_QUERY_RESULT_WAIT_BIT) == VK_SUCCESS)
    {
        auto TickToCpuUs = [&](uint64 Tick) -> uint64
        {
            const int64 DeltaTicks = static_cast<int64>(Tick - Sync.CalibGpuTick);
            const double DeltaUs = static_cast<double>(DeltaTicks) * static_cast<double>(TimestampPeriodNs) * 0.001;
            const int64 AbsUs = static_cast<int64>(Sync.CalibCpuUs) + static_cast<int64>(std::llround(DeltaUs));
            return (AbsUs > 0) ? static_cast<uint64>(AbsUs) : 0ull;
        };

        {
            std::lock_guard Lock(TimestampMutex);
            PassGpuTimesMs.clear();
            for (const auto& Rec : Sync.PendingTimestamps)
            {
                if (Rec.EndQuery > Rec.StartQuery && Rec.EndQuery < Count)
                {
                    const double DeltaNs = static_cast<double>(Results[Rec.EndQuery] - Results[Rec.StartQuery]) * TimestampPeriodNs;
                    PassGpuTimesMs[Rec.PassName] = static_cast<float>(DeltaNs * 1e-6);
                }
            }
            if (Sync.FrameBeginQuery < Count && Sync.FrameEndQuery < Count &&
                Results[Sync.FrameEndQuery] >= Results[Sync.FrameBeginQuery])
            {
                const double TotalNs = static_cast<double>(Results[Sync.FrameEndQuery] - Results[Sync.FrameBeginQuery]) * TimestampPeriodNs;
                LastFrameGpuTotalMs = static_cast<float>(TotalNs * 1e-6);
            }
        }

        if (Sync.bHasCalibration &&
            Sync.FrameBeginQuery < Count && Sync.FrameEndQuery < Count &&
            Results[Sync.FrameEndQuery] >= Results[Sync.FrameBeginQuery])
        {
            const uint64 FrameStartUs = TickToCpuUs(Results[Sync.FrameBeginQuery]);
            const uint64 FrameEndUs = TickToCpuUs(Results[Sync.FrameEndQuery]);

            FThreadSpanEvent GpuOuter{};
            GpuOuter.FrameIndex = Sync.FrameNumber;
            GpuOuter.Lane = EThreadLane::GPUQueue;
            GpuOuter.Category = ESpanCategory::DrawCompute;
            GpuOuter.Depth = 0;
            GpuOuter.StartUs = FrameStartUs;
            GpuOuter.EndUs = std::max(FrameEndUs, FrameStartUs);
            std::snprintf(GpuOuter.Name, sizeof(GpuOuter.Name), "GPU Frame");
            FThreadTimelineProfiler::Get().RecordSpan(GpuOuter);

            for (const auto& Rec : Sync.PendingTimestamps)
            {
                if (Rec.EndQuery > Rec.StartQuery && Rec.EndQuery < Count)
                {
                    const uint64 SUs = TickToCpuUs(Results[Rec.StartQuery]);
                    const uint64 EUs = TickToCpuUs(Results[Rec.EndQuery]);
                    if (EUs > SUs)
                    {
                        FThreadSpanEvent Ev{};
                        Ev.FrameIndex = Sync.FrameNumber;
                        Ev.Lane = EThreadLane::GPUQueue;
                        Ev.Category = ClassifyGpuPassName(Rec.PassName);
                        Ev.Depth = 1;
                        Ev.StartUs = SUs;
                        Ev.EndUs = EUs;
                        std::snprintf(Ev.Name, sizeof(Ev.Name), "%s", Rec.PassName.c_str());
                        FThreadTimelineProfiler::Get().RecordSpan(Ev);
                    }
                }
            }
        }
    }
    Sync.PendingTimestamps.clear();
    Sync.NextQueryIndex = 0;
    Sync.FrameBeginQuery = UINT32_MAX;
    Sync.FrameEndQuery = UINT32_MAX;
    Sync.bHasCalibration = false;
}
