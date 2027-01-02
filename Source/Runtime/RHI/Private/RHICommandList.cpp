#include "RHICommandList.h"
#include "DynamicRHI.h"

FRHICommandPacketPool& FRHICommandPacketPool::Get()
{
    static FRHICommandPacketPool Instance;
    return Instance;
}

TUniquePtr<FRHICommandPacket> FRHICommandPacketPool::Acquire(uint64 FrameNumber)
{
    TUniquePtr<FRHICommandPacket> Packet;
    {
        std::lock_guard<std::mutex> Lock(Mutex);
        if (!FreePackets.empty())
        {
            Packet = std::move(FreePackets.back());
            FreePackets.pop_back();
        }
    }
    if (!Packet)
    {
        Packet = std::make_unique<FRHICommandPacket>();
    }
    Packet->Reset(FrameNumber);
    return Packet;
}

void FRHICommandPacketPool::Release(TUniquePtr<FRHICommandPacket> Packet)
{
    if (!Packet)
    {
        return;
    }
    // Reset outside the pool lock so any deferred resource destruction never deadlocks
    Packet->Reset(0);
    std::lock_guard<std::mutex> Lock(Mutex);
    if (FreePackets.size() < GMaxPooledPackets)
    {
        FreePackets.push_back(std::move(Packet));
    }
}

void FRHICommandList::EnsurePacket()
{
    if (!CurrentPacket)
    {
        CurrentPacket = FRHICommandPacketPool::Get().Acquire(0);
    }
}

void FRHICommandList::BeginFrame(uint64 FrameNumber)
{
    WorkCounters = FRHICommandWorkCounters{};
    CurrentPipelineName.clear();
    RecordedSubOps.clear();
    if (CurrentPacket)
    {
        CurrentPacket->Reset(FrameNumber);
    }
    else
    {
        CurrentPacket = FRHICommandPacketPool::Get().Acquire(FrameNumber);
    }
}

void FRHICommandList::TransitionTexture(const FRHITextureRef& Texture, ERHIAccess Before, ERHIAccess After)
{
    EnsurePacket();
    auto* Cmd = CurrentPacket->PushCommand<FRHICmdTransitionTexture>(ERHICommandType::TransitionTexture);
    Cmd->Texture = CurrentPacket->KeepAlive(Texture);
    Cmd->Before = Before;
    Cmd->After = After;
}

void FRHICommandList::TransitionBuffer(const FRHIBufferRef& Buffer, ERHIAccess Before, ERHIAccess After)
{
    EnsurePacket();
    auto* Cmd = CurrentPacket->PushCommand<FRHICmdTransitionBuffer>(ERHICommandType::TransitionBuffer);
    Cmd->Buffer = CurrentPacket->KeepAlive(Buffer);
    Cmd->Before = Before;
    Cmd->After = After;
}

void FRHICommandList::SubmitBarrierBatch(const FRHIBarrierBatch& Batch)
{
    if (Batch.IsEmpty())
    {
        return;
    }
    EnsurePacket();
    const size_t TexCount = Batch.TextureBarriers.size();
    const size_t BufCount = Batch.BufferBarriers.size();
    const size_t ExtraBytes = TexCount * sizeof(FRHICmdTexBarrierEntry) + BufCount * sizeof(FRHICmdBufBarrierEntry);

    auto* Cmd = CurrentPacket->PushCommand<FRHICmdBarrierBatch>(ERHICommandType::BarrierBatch, ExtraBytes);
    Cmd->TextureCount = static_cast<uint32>(TexCount);
    Cmd->BufferCount = static_cast<uint32>(BufCount);

    auto* TexEntries = reinterpret_cast<FRHICmdTexBarrierEntry*>(Cmd + 1);
    for (size_t i = 0; i < TexCount; ++i)
    {
        TexEntries[i].Texture = CurrentPacket->KeepAlive(Batch.TextureBarriers[i].Texture);
        TexEntries[i].Before = Batch.TextureBarriers[i].Before;
        TexEntries[i].After = Batch.TextureBarriers[i].After;
        TexEntries[i].BaseMipLevel = Batch.TextureBarriers[i].BaseMipLevel;
        TexEntries[i].MipLevelCount = Batch.TextureBarriers[i].MipLevelCount;
        TexEntries[i].BaseArrayLayer = Batch.TextureBarriers[i].BaseArrayLayer;
        TexEntries[i].ArrayLayerCount = Batch.TextureBarriers[i].ArrayLayerCount;
        TexEntries[i].bAliasingBarrier = Batch.TextureBarriers[i].bAliasingBarrier;
    }

    auto* BufEntries = reinterpret_cast<FRHICmdBufBarrierEntry*>(TexEntries + TexCount);
    for (size_t i = 0; i < BufCount; ++i)
    {
        BufEntries[i].Buffer = CurrentPacket->KeepAlive(Batch.BufferBarriers[i].Buffer);
        BufEntries[i].Before = Batch.BufferBarriers[i].Before;
        BufEntries[i].After = Batch.BufferBarriers[i].After;
        BufEntries[i].bAliasingBarrier = Batch.BufferBarriers[i].bAliasingBarrier;
    }
}

void FRHICommandList::RHIMemoryBarrier(ERHIAccess Before, ERHIAccess After)
{
    EnsurePacket();
    auto* Cmd = CurrentPacket->PushCommand<FRHICmdMemoryBarrier>(ERHICommandType::RHIMemoryBarrier);
    Cmd->Before = Before;
    Cmd->After = After;
}

void FRHICommandList::BeginRendering(const FRHIRenderingInfo& Info)
{
    EnsurePacket();
    ++WorkCounters.BeginRenderingCount;
    const size_t ColorCount = Info.ColorAttachments.size();
    const size_t ExtraBytes = ColorCount * sizeof(FRHICmdColorAttachment);

    auto* Cmd = CurrentPacket->PushCommand<FRHICmdBeginRendering>(ERHICommandType::BeginRendering, ExtraBytes);
    Cmd->RenderArea = Info.RenderArea;
    Cmd->ColorAttachmentCount = static_cast<uint32>(ColorCount);
    Cmd->DepthTexture = CurrentPacket->KeepAlive(Info.DepthAttachment.Texture);
    Cmd->DepthLoadOp = Info.DepthAttachment.LoadOp;
    Cmd->DepthStoreOp = Info.DepthAttachment.StoreOp;
    Cmd->ClearDepth = Info.DepthAttachment.ClearDepth;

    auto* Colors = reinterpret_cast<FRHICmdColorAttachment*>(Cmd + 1);
    for (size_t i = 0; i < ColorCount; ++i)
    {
        Colors[i].Texture = CurrentPacket->KeepAlive(Info.ColorAttachments[i].Texture);
        Colors[i].LoadOp = Info.ColorAttachments[i].LoadOp;
        Colors[i].StoreOp = Info.ColorAttachments[i].StoreOp;
        Colors[i].ClearColor = Info.ColorAttachments[i].ClearColor;
    }
}

void FRHICommandList::EndRendering()
{
    EnsurePacket();
    CurrentPacket->AllocateCommand(ERHICommandType::EndRendering, 0);
}

void FRHICommandList::SetViewport(float X, float Y, float Width, float Height, float MinDepth, float MaxDepth)
{
    EnsurePacket();
    auto* Cmd = CurrentPacket->PushCommand<FRHICmdViewport>(ERHICommandType::SetViewport);
    Cmd->X = X;
    Cmd->Y = Y;
    Cmd->Width = Width;
    Cmd->Height = Height;
    Cmd->MinDepth = MinDepth;
    Cmd->MaxDepth = MaxDepth;
}

void FRHICommandList::SetScissor(int32 X, int32 Y, uint32 Width, uint32 Height)
{
    EnsurePacket();
    auto* Cmd = CurrentPacket->PushCommand<FRHICmdScissor>(ERHICommandType::SetScissor);
    Cmd->X = X;
    Cmd->Y = Y;
    Cmd->Width = Width;
    Cmd->Height = Height;
}

void FRHICommandList::SetGraphicsPipeline(const FRHIGraphicsPipelineStateRef& Pipeline)
{
    EnsurePacket();
    if (bRecordSubOpTrace && Pipeline) CurrentPipelineName = Pipeline->GetDebugName();
    auto* Cmd = CurrentPacket->PushCommand<FRHICmdGraphicsPipeline>(ERHICommandType::SetGraphicsPipeline);
    Cmd->Pipeline = CurrentPacket->KeepAlive(Pipeline);
}

void FRHICommandList::SetComputePipeline(const FRHIComputePipelineStateRef& Pipeline)
{
    EnsurePacket();
    if (bRecordSubOpTrace && Pipeline) CurrentPipelineName = Pipeline->GetDebugName();
    auto* Cmd = CurrentPacket->PushCommand<FRHICmdComputePipeline>(ERHICommandType::SetComputePipeline);
    Cmd->Pipeline = CurrentPacket->KeepAlive(Pipeline);
}

void FRHICommandList::SetPushConstants(const void* Data, uint32 SizeBytes)
{
    checkf(SizeBytes <= GMaxPushConstantSize, "PushConstants size %u exceeds %u bytes!", SizeBytes, GMaxPushConstantSize);
    EnsurePacket();
    auto* Cmd = CurrentPacket->PushCommand<FRHICmdPushConstants>(ERHICommandType::SetPushConstants, SizeBytes);
    Cmd->SizeBytes = SizeBytes;
    if (Data && SizeBytes > 0)
    {
        std::memcpy(Cmd + 1, Data, SizeBytes);
    }
}

void FRHICommandList::BindVertexBuffer(const FRHIBufferRef& Buffer, uint64 Offset)
{
    EnsurePacket();
    auto* Cmd = CurrentPacket->PushCommand<FRHICmdBindVertexBuffer>(ERHICommandType::BindVertexBuffer);
    Cmd->Buffer = CurrentPacket->KeepAlive(Buffer);
    Cmd->Offset = Offset;
}

void FRHICommandList::BindIndexBuffer(const FRHIBufferRef& Buffer, uint64 Offset, bool bUInt32)
{
    EnsurePacket();
    auto* Cmd = CurrentPacket->PushCommand<FRHICmdBindIndexBuffer>(ERHICommandType::BindIndexBuffer);
    Cmd->Buffer = CurrentPacket->KeepAlive(Buffer);
    Cmd->Offset = Offset;
    Cmd->bUInt32 = bUInt32 ? 1 : 0;
}

void FRHICommandList::Draw(uint32 VertexCount, uint32 InstanceCount, uint32 FirstVertex, uint32 FirstInstance)
{
    EnsurePacket();
    ++WorkCounters.DrawCount;
    if (bRecordSubOpTrace)
        RecordedSubOps.push_back({ ERHISubOpKind::Draw, CurrentPipelineName, VertexCount, InstanceCount, FirstVertex, "" });
    auto* Cmd = CurrentPacket->PushCommand<FRHICmdDraw>(ERHICommandType::Draw);
    Cmd->VertexCount = VertexCount;
    Cmd->InstanceCount = InstanceCount;
    Cmd->FirstVertex = FirstVertex;
    Cmd->FirstInstance = FirstInstance;
}

void FRHICommandList::DrawIndexed(uint32 IndexCount, uint32 InstanceCount, uint32 FirstIndex, int32 VertexOffset, uint32 FirstInstance)
{
    EnsurePacket();
    ++WorkCounters.DrawCount;
    if (bRecordSubOpTrace)
        RecordedSubOps.push_back({ ERHISubOpKind::DrawIndexed, CurrentPipelineName, IndexCount, InstanceCount, FirstIndex, "" });
    auto* Cmd = CurrentPacket->PushCommand<FRHICmdDrawIndexed>(ERHICommandType::DrawIndexed);
    Cmd->IndexCount = IndexCount;
    Cmd->InstanceCount = InstanceCount;
    Cmd->FirstIndex = FirstIndex;
    Cmd->VertexOffset = VertexOffset;
    Cmd->FirstInstance = FirstInstance;
}

void FRHICommandList::DrawIndirect(const FRHIBufferRef& ArgBuffer, uint64 ArgOffset, uint32 DrawCount, uint32 Stride)
{
    EnsurePacket();
    ++WorkCounters.DrawCount;
    if (bRecordSubOpTrace)
        RecordedSubOps.push_back({ ERHISubOpKind::DrawIndirect, CurrentPipelineName, DrawCount, Stride, 0u, ArgBuffer ? ArgBuffer->GetDebugName() : "" });
    auto* Cmd = CurrentPacket->PushCommand<FRHICmdDrawIndirect>(ERHICommandType::DrawIndirect);
    Cmd->ArgBuffer = CurrentPacket->KeepAlive(ArgBuffer);
    Cmd->ArgOffset = ArgOffset;
    Cmd->DrawCount = DrawCount;
    Cmd->Stride = Stride;
}

void FRHICommandList::DrawIndexedIndirect(const FRHIBufferRef& ArgBuffer, uint64 ArgOffset, uint32 DrawCount, uint32 Stride)
{
    EnsurePacket();
    ++WorkCounters.DrawCount;
    if (bRecordSubOpTrace)
        RecordedSubOps.push_back({ ERHISubOpKind::DrawIndexedIndirect, CurrentPipelineName, DrawCount, Stride, 0u, ArgBuffer ? ArgBuffer->GetDebugName() : "" });
    auto* Cmd = CurrentPacket->PushCommand<FRHICmdDrawIndirect>(ERHICommandType::DrawIndexedIndirect);
    Cmd->ArgBuffer = CurrentPacket->KeepAlive(ArgBuffer);
    Cmd->ArgOffset = ArgOffset;
    Cmd->DrawCount = DrawCount;
    Cmd->Stride = Stride;
}

void FRHICommandList::DrawIndexedIndirectCount(const FRHIBufferRef& ArgBuffer, uint64 ArgOffset, const FRHIBufferRef& CountBuffer, uint64 CountOffset, uint32 MaxDrawCount, uint32 Stride)
{
    EnsurePacket();
    ++WorkCounters.DrawCount;
    if (bRecordSubOpTrace)
        RecordedSubOps.push_back({ ERHISubOpKind::DrawIndexedIndirectCount, CurrentPipelineName, MaxDrawCount, Stride, 0u, ArgBuffer ? ArgBuffer->GetDebugName() : "" });
    auto* Cmd = CurrentPacket->PushCommand<FRHICmdDrawIndexedIndirectCount>(ERHICommandType::DrawIndexedIndirectCount);
    Cmd->ArgBuffer = CurrentPacket->KeepAlive(ArgBuffer);
    Cmd->CountBuffer = CurrentPacket->KeepAlive(CountBuffer);
    Cmd->ArgOffset = ArgOffset;
    Cmd->CountOffset = CountOffset;
    Cmd->MaxDrawCount = MaxDrawCount;
    Cmd->Stride = Stride;
}

void FRHICommandList::DrawMeshTasksIndirect(const FRHIBufferRef& ArgBuffer, uint64 ArgOffset, uint32 DrawCount, uint32 Stride)
{
    EnsurePacket();
    ++WorkCounters.DrawCount;
    if (bRecordSubOpTrace)
        RecordedSubOps.push_back({ ERHISubOpKind::DrawMeshTasksIndirect, CurrentPipelineName, DrawCount, Stride, 0u, ArgBuffer ? ArgBuffer->GetDebugName() : "" });
    auto* Cmd = CurrentPacket->PushCommand<FRHICmdDrawIndirect>(ERHICommandType::DrawMeshTasksIndirect);
    Cmd->ArgBuffer = CurrentPacket->KeepAlive(ArgBuffer);
    Cmd->ArgOffset = ArgOffset;
    Cmd->DrawCount = DrawCount;
    Cmd->Stride = Stride;
}

void FRHICommandList::Dispatch(uint32 GroupCountX, uint32 GroupCountY, uint32 GroupCountZ)
{
    EnsurePacket();
    ++WorkCounters.DispatchCount;
    if (bRecordSubOpTrace)
        RecordedSubOps.push_back({ ERHISubOpKind::Dispatch, CurrentPipelineName, GroupCountX, GroupCountY, GroupCountZ, "" });
    auto* Cmd = CurrentPacket->PushCommand<FRHICmdDispatch>(ERHICommandType::Dispatch);
    Cmd->GroupCountX = GroupCountX;
    Cmd->GroupCountY = GroupCountY;
    Cmd->GroupCountZ = GroupCountZ;
}

void FRHICommandList::DispatchIndirect(const FRHIBufferRef& ArgBuffer, uint64 ArgOffset)
{
    EnsurePacket();
    ++WorkCounters.DispatchCount;
    if (bRecordSubOpTrace)
        RecordedSubOps.push_back({ ERHISubOpKind::DispatchIndirect, CurrentPipelineName, 0u, 0u, 0u, ArgBuffer ? ArgBuffer->GetDebugName() : "" });
    auto* Cmd = CurrentPacket->PushCommand<FRHICmdDispatchIndirect>(ERHICommandType::DispatchIndirect);
    Cmd->ArgBuffer = CurrentPacket->KeepAlive(ArgBuffer);
    Cmd->ArgOffset = ArgOffset;
}

void FRHICommandList::FillBuffer(const FRHIBufferRef& Buffer, uint64 Offset, uint64 SizeBytes, uint32 Value)
{
    EnsurePacket();
    ++WorkCounters.TransferCount;
    if (bRecordSubOpTrace)
        RecordedSubOps.push_back({ ERHISubOpKind::FillBuffer, "", static_cast<uint32>(SizeBytes), Value, 0u, Buffer ? Buffer->GetDebugName() : "" });
    auto* Cmd = CurrentPacket->PushCommand<FRHICmdFillBuffer>(ERHICommandType::FillBuffer);
    Cmd->Buffer = CurrentPacket->KeepAlive(Buffer);
    Cmd->Offset = Offset;
    Cmd->SizeBytes = SizeBytes;
    Cmd->Value = Value;
}

void FRHICommandList::CopyBuffer(const FRHIBufferRef& Src, uint64 SrcOffset, const FRHIBufferRef& Dst, uint64 DstOffset, uint64 SizeBytes)
{
    if (!Src || !Dst || SizeBytes == 0)
    {
        return;
    }
    EnsurePacket();
    ++WorkCounters.TransferCount;
    if (bRecordSubOpTrace)
        RecordedSubOps.push_back({ ERHISubOpKind::CopyBuffer, "", static_cast<uint32>(SizeBytes), 0u, 0u,
            (Src ? Src->GetDebugName() : "?") + " -> " + (Dst ? Dst->GetDebugName() : "?") });
    auto* Cmd = CurrentPacket->PushCommand<FRHICmdCopyBuffer>(ERHICommandType::CopyBuffer);
    Cmd->Src = CurrentPacket->KeepAlive(Src);
    Cmd->SrcOffset = SrcOffset;
    Cmd->Dst = CurrentPacket->KeepAlive(Dst);
    Cmd->DstOffset = DstOffset;
    Cmd->SizeBytes = SizeBytes;
}

void FRHICommandList::UpdateBuffer(const FRHIBufferRef& Buffer, const void* Data, uint64 SizeBytes, uint64 Offset)
{
    if (!Buffer || !Data || SizeBytes == 0)
    {
        return;
    }
    EnsurePacket();
    ++WorkCounters.TransferCount;
    if (bRecordSubOpTrace)
    {
        FRHISubOpRecord Rec{ ERHISubOpKind::UpdateBuffer, "", static_cast<uint32>(SizeBytes), 0u, 0u, Buffer ? Buffer->GetDebugName() : "", {} };
        const size_t Cap = static_cast<size_t>(std::min<uint64>(SizeBytes, 4096ull));
        Rec.InlineData.resize(Cap);
        std::memcpy(Rec.InlineData.data(), Data, Cap);
        RecordedSubOps.push_back(std::move(Rec));
    }
    auto* Cmd = CurrentPacket->PushCommand<FRHICmdUpdateBuffer>(ERHICommandType::UpdateBuffer, static_cast<size_t>(SizeBytes));
    Cmd->Buffer = CurrentPacket->KeepAlive(Buffer);
    Cmd->Offset = Offset;
    Cmd->SizeBytes = SizeBytes;
    std::memcpy(Cmd + 1, Data, static_cast<size_t>(SizeBytes));
}

void FRHICommandList::BeginGpuTimestamp(FStringView PassName)
{
    EnsurePacket();
    const uint32 Len = static_cast<uint32>(PassName.size());
    auto* Cmd = CurrentPacket->PushCommand<FRHICmdTimestamp>(ERHICommandType::BeginTimestamp, static_cast<size_t>(Len) + 1u);
    Cmd->NameLen = Len;
    char* Str = reinterpret_cast<char*>(Cmd + 1);
    if (Len > 0)
    {
        std::memcpy(Str, PassName.data(), Len);
    }
    Str[Len] = '\0';
}

void FRHICommandList::EndGpuTimestamp(FStringView PassName)
{
    EnsurePacket();
    const uint32 Len = static_cast<uint32>(PassName.size());
    auto* Cmd = CurrentPacket->PushCommand<FRHICmdTimestamp>(ERHICommandType::EndTimestamp, static_cast<size_t>(Len) + 1u);
    Cmd->NameLen = Len;
    char* Str = reinterpret_cast<char*>(Cmd + 1);
    if (Len > 0)
    {
        std::memcpy(Str, PassName.data(), Len);
    }
    Str[Len] = '\0';
}

void FRHICommandList::BindTopLevelAS(const FRHIAccelerationStructureRef& TLAS, uint32 Slot)
{
    if (!TLAS) return;
    EnsurePacket();
    const uint32 Idx = static_cast<uint32>(CurrentPacket->KeepAliveAS.size());
    CurrentPacket->KeepAliveAS.push_back(TLAS);
    auto* Cmd = CurrentPacket->PushCommand<FRHICmdBindTopLevelAS>(ERHICommandType::BindTopLevelAS);
    Cmd->ASIndex = Idx;
    Cmd->Slot = Slot;
}

void FRHICommandList::FlushPendingASBuilds()
{
    EnsurePacket();
    ++WorkCounters.TransferCount;
    auto* Cmd = static_cast<FRHICmdFlushPendingASBuilds*>(
        CurrentPacket->AllocateCommand(ERHICommandType::FlushPendingASBuilds, sizeof(FRHICmdFlushPendingASBuilds)));
    Cmd->BatchId = GDynamicRHI ? GDynamicRHI->SealPendingASBatch() : 0ull;
}

void FRHICommandList::ExecuteCustomNative(std::function<void(void*)> Callback)
{
    EnsurePacket();
    ++WorkCounters.CustomNativeCount;
    const uint32 Idx = static_cast<uint32>(CurrentPacket->CustomCallbacks.size());
    CurrentPacket->CustomCallbacks.push_back(std::move(Callback));
    auto* Cmd = CurrentPacket->PushCommand<FRHICmdCustomNative>(ERHICommandType::ExecuteCustomNative);
    Cmd->CallbackIndex = Idx;
}

TUniquePtr<FRHICommandPacket> FRHICommandList::ExtractPacket()
{
    return std::move(CurrentPacket);
}

void FRHICommandListImmediate::SubmitAndFlush()
{
    if (GDynamicRHI && HasCommands())
    {
        GDynamicRHI->SubmitCommandPacket(ExtractPacket(), /*bPresent=*/false);
    }
}


FRHISplitBarrierHandle FRHICommandList::BeginSplitBarrier(const FRHIBarrierBatch& Batch, uint32 EventSlotHint)
{
    if (Batch.IsEmpty())
    {
        return {};
    }
    EnsurePacket();
    FRHISplitBarrierHandle Handle{ EventSlotHint & 63u };
    // Emit begin split command; backends without split-event pool gracefully execute on EndSplitBarrier
    auto* Cmd = CurrentPacket->PushCommand<FRHICmdSplitBarrier>(ERHICommandType::BeginSplitBarrier);
    Cmd->EventIndex = Handle.EventIndex;
    Cmd->TextureCount = static_cast<uint32>(Batch.TextureBarriers.size());
    Cmd->BufferCount = static_cast<uint32>(Batch.BufferBarriers.size());
    return Handle;
}

void FRHICommandList::EndSplitBarrier(FRHISplitBarrierHandle Handle, const FRHIBarrierBatch& Batch)
{
    if (Batch.IsEmpty())
    {
        return;
    }
    (void)Handle;
    SubmitBarrierBatch(Batch);
}

void FRHICommandList::EnqueueQueueSignal(ERHIQueueType Queue, uint64 TimelineValue)
{
    EnsurePacket();
    auto* Cmd = CurrentPacket->PushCommand<FRHICmdQueueSync>(ERHICommandType::QueueSignal);
    Cmd->TargetQueue = Queue;
    Cmd->SourceQueue = Queue;
    Cmd->TimelineValue = TimelineValue;
}

void FRHICommandList::EnqueueQueueWait(ERHIQueueType WaitQueue, ERHIQueueType SignalQueue, uint64 TimelineValue)
{
    EnsurePacket();
    auto* Cmd = CurrentPacket->PushCommand<FRHICmdQueueSync>(ERHICommandType::QueueWait);
    Cmd->TargetQueue = WaitQueue;
    Cmd->SourceQueue = SignalQueue;
    Cmd->TimelineValue = TimelineValue;
}
