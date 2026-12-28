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
};

struct FRHIBufferBarrier
{
    FRHIBufferRef Buffer;
    ERHIAccess Before = ERHIAccess::Unknown;
    ERHIAccess After = ERHIAccess::Unknown;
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
    DrawIndexedIndirectCount,
    Dispatch,
    FillBuffer,
    UpdateBuffer,
    BeginTimestamp,
    EndTimestamp,
    ExecuteCustomNative
};

struct FRHICommandPacket
{
    struct FEntry
    {
        ERHICommandType Type;
        // TransitionTexture / BarrierBatch
        FRHITextureRef Texture;
        ERHIAccess BeforeAccess = ERHIAccess::Unknown;
        ERHIAccess AfterAccess = ERHIAccess::Unknown;
        FRHIBarrierBatch BarrierBatch;
        // BeginRendering
        FRHIRenderingInfo RenderingInfo;
        // Viewport / Scissor
        float X = 0.0f, Y = 0.0f, Width = 0.0f, Height = 0.0f;
        float MinDepth = 0.0f, MaxDepth = 1.0f;
        // Pipeline / Buffers
        FRHIGraphicsPipelineStateRef Pipeline;
        FRHIComputePipelineStateRef ComputePipeline;
        FRHIBufferRef Buffer;
        FRHIBufferRef CountBuffer;
        uint64 Offset = 0;
        uint64 SizeBytes = 0;
        uint64 CountBufferOffset = 0;
        uint32 MaxDrawCount = 0;
        uint32 Stride = 0;
        uint32 FillValue = 0;
        bool bIndexUInt32 = true;
        // Push constants (inline copy up to 128B)
        uint8 PushData[GMaxPushConstantSize]{};
        uint32 PushSize = 0;
        // Host-mapped buffer update bytes (executed strictly after frame-slot semaphore wait on RHIThread)
        TArray<uint8> UpdateBytes;
        // Draw / DrawIndexed / Dispatch
        uint32 VertexCount = 0;
        uint32 IndexCount = 0;
        uint32 InstanceCount = 1;
        uint32 FirstVertex = 0;
        uint32 FirstIndex = 0;
        int32 VertexOffset = 0;
        uint32 FirstInstance = 0;
        uint32 GroupCountX = 1;
        uint32 GroupCountY = 1;
        uint32 GroupCountZ = 1;
        // Timestamp query
        FString TimestampName;
        // Native callback (e.g. ImGui Vulkan draw data on RHI thread)
        std::function<void(void*)> CustomNativeCallback;
    };

    uint64 FrameNumber = 0;
    TArray<FEntry> Commands;

    void Reset(uint64 InFrameNumber)
    {
        FrameNumber = InFrameNumber;
        Commands.clear();
    }
};

// Backend-agnostic command list recorded on Render Thread and executed on RHI Thread
class FRHICommandList
{
public:
    void BeginFrame(uint64 FrameNumber);
    void TransitionTexture(const FRHITextureRef& Texture, ERHIAccess Before, ERHIAccess After);
    void TransitionBuffer(const FRHIBufferRef& Buffer, ERHIAccess Before, ERHIAccess After);
    void SubmitBarrierBatch(const FRHIBarrierBatch& Batch);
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
    void DrawIndexedIndirectCount(const FRHIBufferRef& ArgBuffer, uint64 ArgOffset, const FRHIBufferRef& CountBuffer, uint64 CountOffset, uint32 MaxDrawCount, uint32 Stride);
    void Dispatch(uint32 GroupCountX, uint32 GroupCountY, uint32 GroupCountZ);
    void FillBuffer(const FRHIBufferRef& Buffer, uint64 Offset, uint64 SizeBytes, uint32 Value);
    void UpdateBuffer(const FRHIBufferRef& Buffer, const void* Data, uint64 SizeBytes, uint64 Offset = 0);
    uint32 GetFrameSlot() const
    {
        return static_cast<uint32>((CurrentPacket ? CurrentPacket->FrameNumber : 0ull) % GMaxFramesInFlight);
    }
    void BeginGpuTimestamp(FStringView PassName);
    void EndGpuTimestamp(FStringView PassName);
    void ExecuteCustomNative(std::function<void(void*)> Callback);

    TUniquePtr<FRHICommandPacket> ExtractPacket();
    bool HasCommands() const { return CurrentPacket && !CurrentPacket->Commands.empty(); }

private:
    TUniquePtr<FRHICommandPacket> CurrentPacket = std::make_unique<FRHICommandPacket>();
};

class FRHICommandListImmediate : public FRHICommandList
{
public:
    void SubmitAndFlush();
};
