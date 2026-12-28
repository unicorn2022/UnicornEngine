#include "RHICommandList.h"
#include "DynamicRHI.h"

void FRHICommandList::BeginFrame(uint64 FrameNumber)
{
    if (!CurrentPacket)
    {
        CurrentPacket = std::make_unique<FRHICommandPacket>();
    }
    CurrentPacket->Reset(FrameNumber);
}

void FRHICommandList::TransitionTexture(const FRHITextureRef& Texture, ERHIAccess Before, ERHIAccess After)
{
    auto& E = CurrentPacket->Commands.emplace_back();
    E.Type = ERHICommandType::TransitionTexture;
    E.Texture = Texture;
    E.BeforeAccess = Before;
    E.AfterAccess = After;
}

void FRHICommandList::TransitionBuffer(const FRHIBufferRef& Buffer, ERHIAccess Before, ERHIAccess After)
{
    auto& E = CurrentPacket->Commands.emplace_back();
    E.Type = ERHICommandType::TransitionBuffer;
    E.Buffer = Buffer;
    E.BeforeAccess = Before;
    E.AfterAccess = After;
}

void FRHICommandList::SubmitBarrierBatch(const FRHIBarrierBatch& Batch)
{
    if (Batch.IsEmpty())
    {
        return;
    }
    auto& E = CurrentPacket->Commands.emplace_back();
    E.Type = ERHICommandType::BarrierBatch;
    E.BarrierBatch = Batch;
}

void FRHICommandList::RHIMemoryBarrier(ERHIAccess Before, ERHIAccess After)
{
    auto& E = CurrentPacket->Commands.emplace_back();
    E.Type = ERHICommandType::RHIMemoryBarrier;
    E.BeforeAccess = Before;
    E.AfterAccess = After;
}

void FRHICommandList::BeginRendering(const FRHIRenderingInfo& Info)
{
    auto& E = CurrentPacket->Commands.emplace_back();
    E.Type = ERHICommandType::BeginRendering;
    E.RenderingInfo = Info;
}

void FRHICommandList::EndRendering()
{
    auto& E = CurrentPacket->Commands.emplace_back();
    E.Type = ERHICommandType::EndRendering;
}

void FRHICommandList::SetViewport(float X, float Y, float Width, float Height, float MinDepth, float MaxDepth)
{
    auto& E = CurrentPacket->Commands.emplace_back();
    E.Type = ERHICommandType::SetViewport;
    E.X = X; E.Y = Y; E.Width = Width; E.Height = Height;
    E.MinDepth = MinDepth; E.MaxDepth = MaxDepth;
}

void FRHICommandList::SetScissor(int32 X, int32 Y, uint32 Width, uint32 Height)
{
    auto& E = CurrentPacket->Commands.emplace_back();
    E.Type = ERHICommandType::SetScissor;
    E.X = static_cast<float>(X); E.Y = static_cast<float>(Y);
    E.Width = static_cast<float>(Width); E.Height = static_cast<float>(Height);
}

void FRHICommandList::SetGraphicsPipeline(const FRHIGraphicsPipelineStateRef& Pipeline)
{
    auto& E = CurrentPacket->Commands.emplace_back();
    E.Type = ERHICommandType::SetGraphicsPipeline;
    E.Pipeline = Pipeline;
}

void FRHICommandList::SetComputePipeline(const FRHIComputePipelineStateRef& Pipeline)
{
    auto& E = CurrentPacket->Commands.emplace_back();
    E.Type = ERHICommandType::SetComputePipeline;
    E.ComputePipeline = Pipeline;
}

void FRHICommandList::SetPushConstants(const void* Data, uint32 SizeBytes)
{
    checkf(SizeBytes <= GMaxPushConstantSize, "PushConstants size %u exceeds %u bytes!", SizeBytes, GMaxPushConstantSize);
    auto& E = CurrentPacket->Commands.emplace_back();
    E.Type = ERHICommandType::SetPushConstants;
    std::memcpy(E.PushData, Data, SizeBytes);
    E.PushSize = SizeBytes;
}

void FRHICommandList::BindVertexBuffer(const FRHIBufferRef& Buffer, uint64 Offset)
{
    auto& E = CurrentPacket->Commands.emplace_back();
    E.Type = ERHICommandType::BindVertexBuffer;
    E.Buffer = Buffer;
    E.Offset = Offset;
}

void FRHICommandList::BindIndexBuffer(const FRHIBufferRef& Buffer, uint64 Offset, bool bUInt32)
{
    auto& E = CurrentPacket->Commands.emplace_back();
    E.Type = ERHICommandType::BindIndexBuffer;
    E.Buffer = Buffer;
    E.Offset = Offset;
    E.bIndexUInt32 = bUInt32;
}

void FRHICommandList::Draw(uint32 VertexCount, uint32 InstanceCount, uint32 FirstVertex, uint32 FirstInstance)
{
    auto& E = CurrentPacket->Commands.emplace_back();
    E.Type = ERHICommandType::Draw;
    E.VertexCount = VertexCount;
    E.InstanceCount = InstanceCount;
    E.FirstVertex = FirstVertex;
    E.FirstInstance = FirstInstance;
}

void FRHICommandList::DrawIndexed(uint32 IndexCount, uint32 InstanceCount, uint32 FirstIndex, int32 VertexOffset, uint32 FirstInstance)
{
    auto& E = CurrentPacket->Commands.emplace_back();
    E.Type = ERHICommandType::DrawIndexed;
    E.IndexCount = IndexCount;
    E.InstanceCount = InstanceCount;
    E.FirstIndex = FirstIndex;
    E.VertexOffset = VertexOffset;
    E.FirstInstance = FirstInstance;
}

void FRHICommandList::DrawIndexedIndirectCount(const FRHIBufferRef& ArgBuffer, uint64 ArgOffset, const FRHIBufferRef& CountBuffer, uint64 CountOffset, uint32 MaxDrawCount, uint32 Stride)
{
    auto& E = CurrentPacket->Commands.emplace_back();
    E.Type = ERHICommandType::DrawIndexedIndirectCount;
    E.Buffer = ArgBuffer;
    E.Offset = ArgOffset;
    E.CountBuffer = CountBuffer;
    E.CountBufferOffset = CountOffset;
    E.MaxDrawCount = MaxDrawCount;
    E.Stride = Stride;
}

void FRHICommandList::Dispatch(uint32 GroupCountX, uint32 GroupCountY, uint32 GroupCountZ)
{
    auto& E = CurrentPacket->Commands.emplace_back();
    E.Type = ERHICommandType::Dispatch;
    E.GroupCountX = GroupCountX;
    E.GroupCountY = GroupCountY;
    E.GroupCountZ = GroupCountZ;
}

void FRHICommandList::FillBuffer(const FRHIBufferRef& Buffer, uint64 Offset, uint64 SizeBytes, uint32 Value)
{
    auto& E = CurrentPacket->Commands.emplace_back();
    E.Type = ERHICommandType::FillBuffer;
    E.Buffer = Buffer;
    E.Offset = Offset;
    E.SizeBytes = SizeBytes;
    E.FillValue = Value;
}

void FRHICommandList::UpdateBuffer(const FRHIBufferRef& Buffer, const void* Data, uint64 SizeBytes, uint64 Offset)
{
    if (!Buffer || !Data || SizeBytes == 0)
    {
        return;
    }
    auto& E = CurrentPacket->Commands.emplace_back();
    E.Type = ERHICommandType::UpdateBuffer;
    E.Buffer = Buffer;
    E.Offset = Offset;
    E.SizeBytes = SizeBytes;
    E.UpdateBytes.resize(static_cast<size_t>(SizeBytes));
    std::memcpy(E.UpdateBytes.data(), Data, static_cast<size_t>(SizeBytes));
}

void FRHICommandList::BeginGpuTimestamp(FStringView PassName)
{
    auto& E = CurrentPacket->Commands.emplace_back();
    E.Type = ERHICommandType::BeginTimestamp;
    E.TimestampName = FString(PassName);
}

void FRHICommandList::EndGpuTimestamp(FStringView PassName)
{
    auto& E = CurrentPacket->Commands.emplace_back();
    E.Type = ERHICommandType::EndTimestamp;
    E.TimestampName = FString(PassName);
}

void FRHICommandList::ExecuteCustomNative(std::function<void(void*)> Callback)
{
    auto& E = CurrentPacket->Commands.emplace_back();
    E.Type = ERHICommandType::ExecuteCustomNative;
    E.CustomNativeCallback = std::move(Callback);
}

TUniquePtr<FRHICommandPacket> FRHICommandList::ExtractPacket()
{
    TUniquePtr<FRHICommandPacket> Out = std::move(CurrentPacket);
    CurrentPacket = std::make_unique<FRHICommandPacket>();
    return Out;
}

void FRHICommandListImmediate::SubmitAndFlush()
{
    if (GDynamicRHI && HasCommands())
    {
        GDynamicRHI->SubmitCommandPacket(ExtractPacket(), /*bPresent=*/false);
    }
}
