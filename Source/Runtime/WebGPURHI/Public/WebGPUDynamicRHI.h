#pragma once

#include "DynamicRHI.h"

// Native WebGPU RHI Backend (M18-5 Route W2).
// - Under Emscripten (__EMSCRIPTEN__), binds against <webgpu/webgpu.h> (emdawnwebgpu).
// - On desktop builds, compiles cleanly as a self-contained static-BindGroup profile
//   so unit tests and cross-platform export checks can verify capabilities & resources.
class FWebGPUDynamicRHI final : public FDynamicRHI
{
public:
    FWebGPUDynamicRHI();
    ~FWebGPUDynamicRHI() override;

    bool Initialize(void* NativeSDLWindow, uint32 Width, uint32 Height, bool bEnableRHIThread) override;
    void Shutdown() override;
    void WaitIdle() override;

    const FRHIDeviceCapabilities& GetCapabilities() const override { return Caps; }
    FRHIViewportRef GetViewport() const override { return Viewport; }

    FRHIBufferRef CreateBuffer(const FRHIBufferDesc& Desc, const void* InitialData = nullptr) override;
    FRHITextureRef CreateTexture2D(const FRHITextureDesc& Desc, const void* InitialData = nullptr, uint64 DataSizeBytes = 0) override;
    FRHISamplerRef CreateSampler(const FRHISamplerDesc& Desc) override;
    FRHIShaderRef CreateShader(EShaderFrequency Frequency, TSpan<const uint8> SpirvBytes, FStringView EntryPoint, FStringView DebugName) override;
    FRHIGraphicsPipelineStateRef CreateGraphicsPipelineState(const FRHIGraphicsPipelineDesc& Desc) override;
    FRHIComputePipelineStateRef CreateComputePipelineState(
        const FRHIShaderRef& ComputeShader,
        FStringView DebugName,
        TSpan<const FRHISpecializationConstant> SpecializationConstants = {}) override;

    void BeginFrame_RHI(uint64 FrameNumber) override;
    void SubmitCommandPacket(TUniquePtr<FRHICommandPacket> Packet, bool bPresent = true) override;
    void FlushRHIThread() override;

    uint64 GetValidationErrorCount() const override { return ValidationErrors; }
    uint64 GetCompletedFramesCount() const override { return CompletedFrames; }
    uint32 GetRHIThreadIdHash() const override { return MainThreadIdHash; }

    // Static BindGroup slot mapping (WebGPU does not expose unbounded bindless arrays)
    uint32 GetMaxStaticBindingsPerGroup() const { return 16u; }

private:
    FRHIDeviceCapabilities Caps;
    FRHIViewportRef Viewport;
    uint64 CompletedFrames = 0;
    uint64 ValidationErrors = 0;
    uint32 MainThreadIdHash = 0;
    void* NativeInstance = nullptr;
    void* NativeAdapter = nullptr;
    void* NativeDevice = nullptr;
    void* NativeQueue = nullptr;
    uint32 NextBufferSlot = 0;
    uint32 NextTextureSlot = 2;
    uint32 NextSamplerSlot = 0;
    bool bUsingNativeWgpu = false;
    bool bInitialized = false;
};
