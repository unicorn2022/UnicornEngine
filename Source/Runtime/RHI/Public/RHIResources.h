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
};

class FRHITexture : public IRHIResource
{
public:
    virtual const FRHITextureDesc& GetDesc() const = 0;
    virtual uint32 GetBindlessIndex() const = 0;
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
};

struct FRHIGraphicsPipelineDesc
{
    TSharedPtr<FRHIShader> VertexShader;
    TSharedPtr<FRHIShader> PixelShader;
    FVertexLayoutDesc VertexLayout;
    TArray<EPixelFormat> ColorAttachmentFormats;
    EPixelFormat DepthAttachmentFormat = EPixelFormat::Unknown;
    ECullMode CullMode = ECullMode::Back;
    bool bFrontCounterClockwise = true;
    bool bDepthTestEnable = true;
    bool bDepthWriteEnable = true;
    bool bAdditiveBlend = false;
    ECompareOp DepthCompareOp = ECompareOp::GreaterOrEqual; // Reversed-Z default
    FString DebugName;
};

class FRHIGraphicsPipelineState : public IRHIResource
{
public:
    virtual const FRHIGraphicsPipelineDesc& GetDesc() const = 0;
};

class FRHIViewport
{
public:
    virtual ~FRHIViewport() = default;
    virtual FIntPoint GetSize() const = 0;
    virtual void Resize(uint32 NewWidth, uint32 NewHeight) = 0;
    virtual TSharedPtr<FRHITexture> GetCurrentBackBuffer() const = 0;
    virtual TSharedPtr<FRHITexture> GetDepthTexture() const = 0;
};

using FRHIBufferRef = TSharedPtr<FRHIBuffer>;
using FRHITextureRef = TSharedPtr<FRHITexture>;
using FRHISamplerRef = TSharedPtr<FRHISampler>;
using FRHIShaderRef = TSharedPtr<FRHIShader>;
using FRHIGraphicsPipelineStateRef = TSharedPtr<FRHIGraphicsPipelineState>;
using FRHIViewportRef = TSharedPtr<FRHIViewport>;
