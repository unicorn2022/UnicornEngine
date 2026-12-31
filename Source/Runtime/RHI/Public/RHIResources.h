#pragma once

#include "RHIDefinitions.h"

class IRHIResource
{
public:
    virtual ~IRHIResource() = default;
    virtual const FString& GetDebugName() const = 0;
};

class FRHIBuffer : public IRHIResource
{
public:
    virtual uint64 GetSize() const = 0;
    virtual uint64 GetDeviceAddress() const = 0;
    virtual void* GetMappedData() const = 0;
    virtual uint32 GetBindlessIndex() const { return UINT32_MAX; }
    virtual void UpdateData(const void* Data, uint64 SizeBytes, uint64 Offset = 0) = 0;
};

class FRHITexture : public IRHIResource
{
public:
    virtual const FRHITextureDesc& GetDesc() const = 0;
    virtual uint32 GetBindlessIndex() const = 0;
    virtual uint32 GetBindlessUAVIndex() const { return UINT32_MAX; }
    virtual uint32 GetMipBindlessUAVIndex(uint32 Mip) const { (void)Mip; return GetBindlessUAVIndex(); }
};

class FRHISampler : public IRHIResource
{
public:
    virtual uint32 GetBindlessIndex() const = 0;
};

class FRHIShader : public IRHIResource
{
public:
    virtual EShaderFrequency GetFrequency() const = 0;
    virtual const FString& GetEntryPoint() const = 0;
    virtual uint32 GetReflectedPushConstantSize() const { return 0; }
    virtual uint32 GetReflectedDescriptorSetMask() const { return 1u; }
};

struct FRHISpecializationConstant
{
    uint32 ConstantId = 0;
    uint32 Value = 0;
};

struct FRHIGraphicsPipelineDesc
{
    TSharedPtr<FRHIShader> VertexShader;
    TSharedPtr<FRHIShader> TaskShader;
    TSharedPtr<FRHIShader> MeshShader;
    TSharedPtr<FRHIShader> PixelShader;
    FVertexLayoutDesc VertexLayout;
    TArray<EPixelFormat> ColorAttachmentFormats;
    EPixelFormat DepthAttachmentFormat = EPixelFormat::Unknown;
    ECullMode CullMode = ECullMode::Back;
    // Left-handed Z-Up + Vulkan Y-flipped PerspectiveReversedZ projects outward-facing triangles clockwise
    bool bFrontCounterClockwise = false;
    bool bDepthTestEnable = true;
    bool bDepthWriteEnable = true;
    bool bAdditiveBlend = false;
    bool bAlphaBlend = false;
    ECompareOp DepthCompareOp = ECompareOp::GreaterOrEqual; // Reversed-Z default
    FString DebugName;
    TArray<FRHISpecializationConstant> SpecializationConstants;
};

class FRHIGraphicsPipelineState : public IRHIResource
{
public:
    virtual const FRHIGraphicsPipelineDesc& GetDesc() const = 0;
};

class FRHIComputePipelineState : public IRHIResource
{
public:
    virtual const TSharedPtr<FRHIShader>& GetComputeShader() const = 0;
};

class FRHIViewport
{
public:
    virtual ~FRHIViewport() = default;
    virtual FIntPoint GetSize() const = 0;
    virtual void Resize(uint32 NewWidth, uint32 NewHeight) = 0;
    virtual bool NeedsResize() const { return false; }
    virtual TSharedPtr<FRHITexture> GetCurrentBackBuffer() const = 0;
    virtual TSharedPtr<FRHITexture> GetDepthTexture() const = 0;
};

class FRHIAccelerationStructure : public IRHIResource
{
public:
    virtual uint64 GetDeviceAddress() const = 0;
    virtual uint64 GetStorageSizeBytes() const { return 0; }
};

class FRHIMemoryHeap : public IRHIResource
{
public:
    virtual uint64 GetSizeBytes() const = 0;
    virtual uint64 GetAlignment() const = 0;
    virtual uint32 GetMemoryTypeBits() const = 0;
};

using FRHIBufferRef = TSharedPtr<FRHIBuffer>;
using FRHITextureRef = TSharedPtr<FRHITexture>;
using FRHISamplerRef = TSharedPtr<FRHISampler>;
using FRHIShaderRef = TSharedPtr<FRHIShader>;
using FRHIGraphicsPipelineStateRef = TSharedPtr<FRHIGraphicsPipelineState>;
using FRHIComputePipelineStateRef = TSharedPtr<FRHIComputePipelineState>;
using FRHIAccelerationStructureRef = TSharedPtr<FRHIAccelerationStructure>;
using FRHIMemoryHeapRef = TSharedPtr<FRHIMemoryHeap>;
using FRHIViewportRef = TSharedPtr<FRHIViewport>;
