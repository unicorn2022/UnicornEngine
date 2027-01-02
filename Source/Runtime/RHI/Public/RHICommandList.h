#pragma once

#include "RHIResources.h"

struct FRHIRenderTargetBinding
{
    FRHITextureRef Texture;
    ELoadOp LoadOp = ELoadOp::Clear;
    EStoreOp StoreOp = EStoreOp::Store;
    FLinearColor ClearColor = FLinearColor(0.05f, 0.06f, 0.09f, 1.0f);
};

struct FRHIDepthBinding
{
    FRHITextureRef Texture;
    ELoadOp LoadOp = ELoadOp::Clear;
    EStoreOp StoreOp = EStoreOp::Store;
    float ClearDepth = 0.0f; // Reversed-Z far plane
};

struct FRHIRenderingInfo
{
    FIntPoint RenderArea{ 1, 1 };
    TArray<FRHIRenderTargetBinding> ColorAttachments;
    FRHIDepthBinding DepthAttachment;
};

struct FRHITextureBarrier
{
    FRHITextureRef Texture;
    ERHIAccess Before = ERHIAccess::Unknown;
    ERHIAccess After = ERHIAccess::Unknown;
    uint32 BaseMipLevel = 0;
    uint32 MipLevelCount = UINT32_MAX;
    uint32 BaseArrayLayer = 0;
    uint32 ArrayLayerCount = UINT32_MAX;
    bool bAliasingBarrier = false;
};

struct FRHIBufferBarrier
{
    FRHIBufferRef Buffer;
    ERHIAccess Before = ERHIAccess::Unknown;
    ERHIAccess After = ERHIAccess::Unknown;
    bool bAliasingBarrier = false;
};

struct FRHIBarrierBatch
{
    TArray<FRHITextureBarrier> TextureBarriers;
    TArray<FRHIBufferBarrier> BufferBarriers;

    bool IsEmpty() const { return TextureBarriers.empty() && BufferBarriers.empty(); }
};

enum class ERHICommandType : uint8
{
    TransitionTexture = 0,
    TransitionBuffer,
    BarrierBatch,
    RHIMemoryBarrier,
    BeginRendering,
    EndRendering,
    SetViewport,
    SetScissor,
    SetGraphicsPipeline,
    SetComputePipeline,
    SetPushConstants,
    BindVertexBuffer,
    BindIndexBuffer,
    Draw,
    DrawIndexed,
    DrawIndirect,
    DrawIndexedIndirect,
    DrawIndexedIndirectCount,
    DrawMeshTasksIndirect,
    Dispatch,
    DispatchIndirect,
    FillBuffer,
    CopyBuffer,
    UpdateBuffer,
    BeginTimestamp,
    EndTimestamp,
    BindTopLevelAS,
    FlushPendingASBuilds,
    ExecuteCustomNative,
    BeginSplitBarrier,
    EndSplitBarrier,
    QueueSignal,
    QueueWait
};

// ============================================================================
// Linear Arena Command Allocator (Zero per-command heap allocations in steady state)
// ============================================================================
class FLinearCommandAllocator
{
public:
    static constexpr size_t GDefaultChunkSize = 256 * 1024; // 256 KB

    struct FChunk
    {
        TUniquePtr<uint8[]> Data;
        size_t Capacity = 0;
        size_t Offset = 0;
    };

    static constexpr size_t AlignUp8(size_t Value)
    {
        return (Value + 7u) & ~static_cast<size_t>(7u);
    }

    FLinearCommandAllocator() = default;
    FLinearCommandAllocator(const FLinearCommandAllocator&) = delete;
    FLinearCommandAllocator& operator=(const FLinearCommandAllocator&) = delete;
    FLinearCommandAllocator(FLinearCommandAllocator&&) noexcept = default;
    FLinearCommandAllocator& operator=(FLinearCommandAllocator&&) noexcept = default;

    void* Allocate(size_t Bytes)
    {
        const size_t AlignedBytes = AlignUp8(std::max<size_t>(Bytes, 8u));
        while (CurrentChunkIndex < Chunks.size())
        {
            FChunk& Chunk = Chunks[CurrentChunkIndex];
            if (Chunk.Offset + AlignedBytes <= Chunk.Capacity)
            {
                uint8* Ptr = Chunk.Data.get() + Chunk.Offset;
                Chunk.Offset += AlignedBytes;
                TotalBytesUsed += AlignedBytes;
                return Ptr;
            }
            ++CurrentChunkIndex;
        }

        const size_t NewCap = std::max<size_t>(GDefaultChunkSize, AlignedBytes * 2u);
        FChunk NewChunk;
        NewChunk.Data = std::make_unique<uint8[]>(NewCap);
        NewChunk.Capacity = NewCap;
        NewChunk.Offset = AlignedBytes;
        ++ChunkAllocCount;

        uint8* Ptr = NewChunk.Data.get();
        TotalBytesUsed += AlignedBytes;
        CurrentChunkIndex = Chunks.size();
        Chunks.push_back(std::move(NewChunk));
        return Ptr;
    }

    void Reset()
    {
        for (FChunk& Chunk : Chunks)
        {
            Chunk.Offset = 0;
        }
        CurrentChunkIndex = 0;
        TotalBytesUsed = 0;
    }

    const TArray<FChunk>& GetChunks() const { return Chunks; }
    size_t GetTotalBytesUsed() const { return TotalBytesUsed; }
    size_t GetChunkCount() const { return Chunks.size(); }
    uint64 GetChunkAllocCount() const { return ChunkAllocCount; }

private:
    TArray<FChunk> Chunks;
    size_t CurrentChunkIndex = 0;
    size_t TotalBytesUsed = 0;
    uint64 ChunkAllocCount = 0;
};

// ============================================================================
// Compact POD command stream records (raw pointers only; lifetime kept alive in packet)
// ============================================================================
struct FRHICmdHeader
{
    ERHICommandType Type = ERHICommandType::Draw;
    uint8 Flags = 0;
    uint16 Reserved = 0;
    uint32 ByteSize = 0; // Total aligned bytes including this header
};
static_assert(sizeof(FRHICmdHeader) == 8, "FRHICmdHeader must be 8 bytes");

struct FRHICmdTransitionTexture
{
    FRHITexture* Texture = nullptr;
    ERHIAccess Before = ERHIAccess::Unknown;
    ERHIAccess After = ERHIAccess::Unknown;
    bool bAliasingBarrier = false;
};

struct FRHICmdTransitionBuffer
{
    FRHIBuffer* Buffer = nullptr;
    ERHIAccess Before = ERHIAccess::Unknown;
    ERHIAccess After = ERHIAccess::Unknown;
    bool bAliasingBarrier = false;
};

struct FRHICmdMemoryBarrier
{
    ERHIAccess Before = ERHIAccess::UAVCompute;
    ERHIAccess After = ERHIAccess::UAVCompute;
};

struct FRHICmdTexBarrierEntry
{
    FRHITexture* Texture = nullptr;
    ERHIAccess Before = ERHIAccess::Unknown;
    ERHIAccess After = ERHIAccess::Unknown;
    uint32 BaseMipLevel = 0;
    uint32 MipLevelCount = UINT32_MAX;
    uint32 BaseArrayLayer = 0;
    uint32 ArrayLayerCount = UINT32_MAX;
    bool bAliasingBarrier = false;
};

struct FRHICmdBufBarrierEntry
{
    FRHIBuffer* Buffer = nullptr;
    ERHIAccess Before = ERHIAccess::Unknown;
    ERHIAccess After = ERHIAccess::Unknown;
    bool bAliasingBarrier = false;
};

struct FRHICmdBarrierBatch
{
    uint32 TextureCount = 0;
    uint32 BufferCount = 0;
    // Followed inline by FRHICmdTexBarrierEntry[TextureCount], then FRHICmdBufBarrierEntry[BufferCount]
};

struct FRHICmdColorAttachment
{
    FRHITexture* Texture = nullptr;
    ELoadOp LoadOp = ELoadOp::Clear;
    EStoreOp StoreOp = EStoreOp::Store;
    FLinearColor ClearColor;
};

struct FRHICmdBeginRendering
{
    FIntPoint RenderArea{ 1, 1 };
    uint32 ColorAttachmentCount = 0;
    FRHITexture* DepthTexture = nullptr;
    ELoadOp DepthLoadOp = ELoadOp::Clear;
    EStoreOp DepthStoreOp = EStoreOp::Store;
    float ClearDepth = 0.0f;
    // Followed inline by FRHICmdColorAttachment[ColorAttachmentCount]
};

struct FRHICmdViewport
{
    float X = 0.0f;
    float Y = 0.0f;
    float Width = 0.0f;
    float Height = 0.0f;
    float MinDepth = 0.0f;
    float MaxDepth = 1.0f;
};

struct FRHICmdScissor
{
    int32 X = 0;
    int32 Y = 0;
    uint32 Width = 0;
    uint32 Height = 0;
};

struct FRHICmdGraphicsPipeline
{
    FRHIGraphicsPipelineState* Pipeline = nullptr;
};

struct FRHICmdComputePipeline
{
    FRHIComputePipelineState* Pipeline = nullptr;
};

struct FRHICmdPushConstants
{
    uint32 SizeBytes = 0;
    // Followed inline by uint8[SizeBytes]
};

struct FRHICmdBindVertexBuffer
{
    FRHIBuffer* Buffer = nullptr;
    uint64 Offset = 0;
};

struct FRHICmdBindIndexBuffer
{
    FRHIBuffer* Buffer = nullptr;
    uint64 Offset = 0;
    uint8 bUInt32 = 1;
};

struct FRHICmdDraw
{
    uint32 VertexCount = 0;
    uint32 InstanceCount = 1;
    uint32 FirstVertex = 0;
    uint32 FirstInstance = 0;
};

struct FRHICmdDrawIndexed
{
    uint32 IndexCount = 0;
    uint32 InstanceCount = 1;
    uint32 FirstIndex = 0;
    int32 VertexOffset = 0;
    uint32 FirstInstance = 0;
};

struct FRHICmdDrawIndexedIndirectCount
{
    FRHIBuffer* ArgBuffer = nullptr;
    FRHIBuffer* CountBuffer = nullptr;
    uint64 ArgOffset = 0;
    uint64 CountOffset = 0;
    uint32 MaxDrawCount = 0;
    uint32 Stride = 0;
};

struct FRHICmdDrawIndirect
{
    FRHIBuffer* ArgBuffer = nullptr;
    uint64 ArgOffset = 0;
    uint32 DrawCount = 1;
    uint32 Stride = 0;
};

struct FRHICmdDispatch
{
    uint32 GroupCountX = 1;
    uint32 GroupCountY = 1;
    uint32 GroupCountZ = 1;
};

struct FRHICmdDispatchIndirect
{
    FRHIBuffer* ArgBuffer = nullptr;
    uint64 ArgOffset = 0;
};

struct FRHICmdFillBuffer
{
    FRHIBuffer* Buffer = nullptr;
    uint64 Offset = 0;
    uint64 SizeBytes = 0;
    uint32 Value = 0;
};

struct FRHICmdCopyBuffer
{
    FRHIBuffer* Src = nullptr;
    uint64 SrcOffset = 0;
    FRHIBuffer* Dst = nullptr;
    uint64 DstOffset = 0;
    uint64 SizeBytes = 0;
};

struct FRHICmdUpdateBuffer
{
    FRHIBuffer* Buffer = nullptr;
    uint64 Offset = 0;
    uint64 SizeBytes = 0;
    // Followed inline by uint8[SizeBytes]
};

struct FRHICmdTimestamp
{
    uint32 NameLen = 0;
    // Followed inline by null-terminated char[NameLen + 1]
};

struct FRHICmdCustomNative
{
    uint32 CallbackIndex = 0;
};

struct FRHICmdBindTopLevelAS
{
    uint32 ASIndex = 0;
    uint32 Slot = 0;
};

struct FRHICmdFlushPendingASBuilds
{
    uint64 BatchId = 0;
};

struct FRHICommandPacket
{
    static constexpr size_t GRecentCacheSize = 16;

    uint64 FrameNumber = 0;
    FLinearCommandAllocator Arena;
    uint32 CommandCount = 0;

    // Packet-level keep-alive arrays (cleared without shrinking on Reset)
    TArray<FRHITextureRef> KeepAliveTextures;
    TArray<FRHIBufferRef> KeepAliveBuffers;
    TArray<FRHIGraphicsPipelineStateRef> KeepAliveGraphicsPSOs;
    TArray<FRHIComputePipelineStateRef> KeepAliveComputePSOs;
    TArray<FRHIAccelerationStructureRef> KeepAliveAS;
    TArray<std::function<void(void*)>> CustomCallbacks;

    // Small O(1) recent-pointer caches to avoid duplicate shared_ptr pushes in hot loops
    FRHITexture* RecentTextures[GRecentCacheSize]{};
    FRHIBuffer* RecentBuffers[GRecentCacheSize]{};
    FRHIGraphicsPipelineState* RecentGraphicsPSOs[GRecentCacheSize]{};
    FRHIComputePipelineState* RecentComputePSOs[GRecentCacheSize]{};
    uint32 RecentTexCursor = 0;
    uint32 RecentBufCursor = 0;
    uint32 RecentGfxPSOCursor = 0;
    uint32 RecentCmpPSOCursor = 0;

    FRHICommandPacket()
    {
        KeepAliveTextures.reserve(256);
        KeepAliveBuffers.reserve(256);
        KeepAliveGraphicsPSOs.reserve(64);
        KeepAliveComputePSOs.reserve(64);
    }

    FRHITexture* KeepAlive(const FRHITextureRef& Tex)
    {
        if (!Tex) return nullptr;
        FRHITexture* Raw = Tex.get();
        for (size_t i = 0; i < GRecentCacheSize; ++i)
        {
            if (RecentTextures[i] == Raw) return Raw;
        }
        RecentTextures[RecentTexCursor++ % GRecentCacheSize] = Raw;
        KeepAliveTextures.push_back(Tex);
        return Raw;
    }

    FRHIBuffer* KeepAlive(const FRHIBufferRef& Buf)
    {
        if (!Buf) return nullptr;
        FRHIBuffer* Raw = Buf.get();
        for (size_t i = 0; i < GRecentCacheSize; ++i)
        {
            if (RecentBuffers[i] == Raw) return Raw;
        }
        RecentBuffers[RecentBufCursor++ % GRecentCacheSize] = Raw;
        KeepAliveBuffers.push_back(Buf);
        return Raw;
    }

    FRHIGraphicsPipelineState* KeepAlive(const FRHIGraphicsPipelineStateRef& PSO)
    {
        if (!PSO) return nullptr;
        FRHIGraphicsPipelineState* Raw = PSO.get();
        for (size_t i = 0; i < GRecentCacheSize; ++i)
        {
            if (RecentGraphicsPSOs[i] == Raw) return Raw;
        }
        RecentGraphicsPSOs[RecentGfxPSOCursor++ % GRecentCacheSize] = Raw;
        KeepAliveGraphicsPSOs.push_back(PSO);
        return Raw;
    }

    FRHIComputePipelineState* KeepAlive(const FRHIComputePipelineStateRef& PSO)
    {
        if (!PSO) return nullptr;
        FRHIComputePipelineState* Raw = PSO.get();
        for (size_t i = 0; i < GRecentCacheSize; ++i)
        {
            if (RecentComputePSOs[i] == Raw) return Raw;
        }
        RecentComputePSOs[RecentCmpPSOCursor++ % GRecentCacheSize] = Raw;
        KeepAliveComputePSOs.push_back(PSO);
        return Raw;
    }

    void* AllocateCommand(ERHICommandType Type, size_t PayloadBytes)
    {
        const size_t TotalBytes = FLinearCommandAllocator::AlignUp8(sizeof(FRHICmdHeader) + PayloadBytes);
        uint8* Base = static_cast<uint8*>(Arena.Allocate(TotalBytes));
        auto* Header = reinterpret_cast<FRHICmdHeader*>(Base);
        Header->Type = Type;
        Header->Flags = 0;
        Header->Reserved = 0;
        Header->ByteSize = static_cast<uint32>(TotalBytes);
        ++CommandCount;
        return Base + sizeof(FRHICmdHeader);
    }

    template<typename T>
    T* PushCommand(ERHICommandType Type, size_t ExtraBytes = 0)
    {
        void* Payload = AllocateCommand(Type, sizeof(T) + ExtraBytes);
        return new (Payload) T();
    }

    template<typename Fn>
    void ForEachCommand(Fn&& Visitor) const
    {
        for (const auto& Chunk : Arena.GetChunks())
        {
            size_t Offset = 0;
            while (Offset + sizeof(FRHICmdHeader) <= Chunk.Offset)
            {
                const auto* Header = reinterpret_cast<const FRHICmdHeader*>(Chunk.Data.get() + Offset);
                if (Header->ByteSize < sizeof(FRHICmdHeader) || Offset + Header->ByteSize > Chunk.Offset)
                {
                    break;
                }
                const void* Payload = Chunk.Data.get() + Offset + sizeof(FRHICmdHeader);
                Visitor(Header->Type, Payload);
                Offset += Header->ByteSize;
            }
        }
    }

    void Reset(uint64 InFrameNumber)
    {
        FrameNumber = InFrameNumber;
        Arena.Reset();
        CommandCount = 0;
        KeepAliveTextures.clear();
        KeepAliveBuffers.clear();
        KeepAliveGraphicsPSOs.clear();
        KeepAliveComputePSOs.clear();
        KeepAliveAS.clear();
        CustomCallbacks.clear();
        std::memset(RecentTextures, 0, sizeof(RecentTextures));
        std::memset(RecentBuffers, 0, sizeof(RecentBuffers));
        std::memset(RecentGraphicsPSOs, 0, sizeof(RecentGraphicsPSOs));
        std::memset(RecentComputePSOs, 0, sizeof(RecentComputePSOs));
        RecentTexCursor = 0;
        RecentBufCursor = 0;
        RecentGfxPSOCursor = 0;
        RecentCmpPSOCursor = 0;
    }

    uint32 GetCommandCount() const { return CommandCount; }
    size_t GetArenaBytesUsed() const { return Arena.GetTotalBytesUsed(); }
    size_t GetArenaChunkCount() const { return Arena.GetChunkCount(); }
    uint64 GetArenaChunkAllocCount() const { return Arena.GetChunkAllocCount(); }
};

// Thread-safe reusable pool of warm FRHICommandPacket instances
class FRHICommandPacketPool
{
public:
    static FRHICommandPacketPool& Get();

    TUniquePtr<FRHICommandPacket> Acquire(uint64 FrameNumber);
    void Release(TUniquePtr<FRHICommandPacket> Packet);

private:
    static constexpr size_t GMaxPooledPackets = 8;
    std::mutex Mutex;
    TArray<TUniquePtr<FRHICommandPacket>> FreePackets;
};

struct FRHICommandWorkCounters
{
    uint32 BeginRenderingCount = 0;
    uint32 DrawCount = 0;
    uint32 DispatchCount = 0;
    uint32 TransferCount = 0;
    uint32 CustomNativeCount = 0;
};

enum class ERHISubOpKind : uint8
{
    Dispatch = 0,
    DispatchIndirect,
    Draw,
    DrawIndexed,
    DrawIndirect,
    DrawIndexedIndirect,
    DrawIndexedIndirectCount,
    DrawMeshTasksIndirect,
    CopyBuffer,
    FillBuffer,
    UpdateBuffer
};

struct FRHISubOpRecord
{
    ERHISubOpKind Kind = ERHISubOpKind::Dispatch;
    FString PipelineName;
    uint32 Param0 = 0;
    uint32 Param1 = 0;
    uint32 Param2 = 0;
    FString ResourceHint;
    TArray<uint8> InlineData;
};

// Backend-agnostic command list recorded on Render Thread and executed on RHI Thread
struct FRHICmdSplitBarrier
{
    uint32 EventIndex = UINT32_MAX;
    uint32 TextureCount = 0;
    uint32 BufferCount = 0;
};

struct FRHICmdQueueSync
{
    ERHIQueueType TargetQueue = ERHIQueueType::Graphics;
    ERHIQueueType SourceQueue = ERHIQueueType::Graphics;
    uint64 TimelineValue = 0;
};

class FRHICommandList
{
public:
    void BeginFrame(uint64 FrameNumber);
    void TransitionTexture(const FRHITextureRef& Texture, ERHIAccess Before, ERHIAccess After);
    void TransitionBuffer(const FRHIBufferRef& Buffer, ERHIAccess Before, ERHIAccess After);
    void SubmitBarrierBatch(const FRHIBarrierBatch& Batch);
    FRHISplitBarrierHandle BeginSplitBarrier(const FRHIBarrierBatch& Batch, uint32 EventSlotHint = 0);
    void EndSplitBarrier(FRHISplitBarrierHandle Handle, const FRHIBarrierBatch& Batch);
    void EnqueueQueueSignal(ERHIQueueType Queue, uint64 TimelineValue);
    void EnqueueQueueWait(ERHIQueueType WaitQueue, ERHIQueueType SignalQueue, uint64 TimelineValue);
    void RHIMemoryBarrier(ERHIAccess Before = ERHIAccess::UAVCompute, ERHIAccess After = ERHIAccess::UAVCompute);
    void BeginRendering(const FRHIRenderingInfo& Info);
    void EndRendering();
    void SetViewport(float X, float Y, float Width, float Height, float MinDepth = 0.0f, float MaxDepth = 1.0f);
    void SetScissor(int32 X, int32 Y, uint32 Width, uint32 Height);
    void SetGraphicsPipeline(const FRHIGraphicsPipelineStateRef& Pipeline);
    void SetComputePipeline(const FRHIComputePipelineStateRef& Pipeline);
    void SetPushConstants(const void* Data, uint32 SizeBytes);
    void BindVertexBuffer(const FRHIBufferRef& Buffer, uint64 Offset = 0);
    void BindIndexBuffer(const FRHIBufferRef& Buffer, uint64 Offset = 0, bool bUInt32 = true);
    void Draw(uint32 VertexCount, uint32 InstanceCount = 1, uint32 FirstVertex = 0, uint32 FirstInstance = 0);
    void DrawIndexed(uint32 IndexCount, uint32 InstanceCount = 1, uint32 FirstIndex = 0, int32 VertexOffset = 0, uint32 FirstInstance = 0);
    void DrawIndirect(const FRHIBufferRef& ArgBuffer, uint64 ArgOffset, uint32 DrawCount, uint32 Stride);
    void DrawIndexedIndirect(const FRHIBufferRef& ArgBuffer, uint64 ArgOffset, uint32 DrawCount, uint32 Stride);
    void DrawIndexedIndirectCount(const FRHIBufferRef& ArgBuffer, uint64 ArgOffset, const FRHIBufferRef& CountBuffer, uint64 CountOffset, uint32 MaxDrawCount, uint32 Stride);
    void DrawMeshTasksIndirect(const FRHIBufferRef& ArgBuffer, uint64 ArgOffset, uint32 DrawCount, uint32 Stride);
    void Dispatch(uint32 GroupCountX, uint32 GroupCountY, uint32 GroupCountZ);
    void DispatchIndirect(const FRHIBufferRef& ArgBuffer, uint64 ArgOffset = 0);
    void FillBuffer(const FRHIBufferRef& Buffer, uint64 Offset, uint64 SizeBytes, uint32 Value);
    void CopyBuffer(const FRHIBufferRef& Src, uint64 SrcOffset, const FRHIBufferRef& Dst, uint64 DstOffset, uint64 SizeBytes);
    void UpdateBuffer(const FRHIBufferRef& Buffer, const void* Data, uint64 SizeBytes, uint64 Offset = 0);
    uint32 GetFrameSlot() const
    {
        return static_cast<uint32>((CurrentPacket ? CurrentPacket->FrameNumber : 0ull) % GMaxFramesInFlight);
    }
    void BeginGpuTimestamp(FStringView PassName);
    void EndGpuTimestamp(FStringView PassName);
    void BindTopLevelAS(const FRHIAccelerationStructureRef& TLAS, uint32 Slot);
    void FlushPendingASBuilds();
    void ExecuteCustomNative(std::function<void(void*)> Callback);

    TUniquePtr<FRHICommandPacket> ExtractPacket();
    bool HasCommands() const { return CurrentPacket && CurrentPacket->GetCommandCount() > 0; }
    uint32 GetCommandCount() const { return CurrentPacket ? CurrentPacket->GetCommandCount() : 0; }
    size_t GetArenaBytesUsed() const { return CurrentPacket ? CurrentPacket->GetArenaBytesUsed() : 0; }
    uint64 GetArenaChunkAllocCount() const { return CurrentPacket ? CurrentPacket->GetArenaChunkAllocCount() : 0; }
    const FRHICommandWorkCounters& GetWorkCounters() const { return WorkCounters; }
    void SetRecordSubOpTrace(bool bEnable) { bRecordSubOpTrace = bEnable; }
    bool IsRecordingSubOpTrace() const { return bRecordSubOpTrace; }
    const TArray<FRHISubOpRecord>& GetRecordedSubOps() const { return RecordedSubOps; }

private:
    void EnsurePacket();
    TUniquePtr<FRHICommandPacket> CurrentPacket;
    FRHICommandWorkCounters WorkCounters{};
    bool bRecordSubOpTrace = false;
    FString CurrentPipelineName;
    TArray<FRHISubOpRecord> RecordedSubOps;
};

class FRHICommandListImmediate : public FRHICommandList
{
public:
    void SubmitAndFlush();
};
