#include "WebGPUDynamicRHI.h"
#include <cstring>
#include <thread>

#ifdef __EMSCRIPTEN__
#include <webgpu/webgpu.h>
#endif

namespace
{
    class FWebGPUBuffer final : public FRHIBuffer
    {
    public:
        FWebGPUBuffer(const FRHIBufferDesc& InDesc, const void* InitialData, uint32 InSlot)
            : Desc(InDesc)
            , SlotIndex(InSlot)
            , Storage(static_cast<size_t>(std::max<uint64>(1, InDesc.SizeBytes)), 0)
        {
            if (InitialData && InDesc.SizeBytes > 0)
            {
                std::memcpy(Storage.data(), InitialData, static_cast<size_t>(InDesc.SizeBytes));
            }
        }

        const FString& GetDebugName() const override { return Desc.DebugName; }
        uint64 GetSize() const override { return Desc.SizeBytes; }
        uint64 GetDeviceAddress() const override { return reinterpret_cast<uint64>(Storage.data()); }
        void* GetMappedData() const override { return const_cast<uint8*>(Storage.data()); }
        uint32 GetBindlessIndex() const override { return SlotIndex; }

        void UpdateData(const void* Data, uint64 SizeBytes, uint64 Offset) override
        {
            if (!Data || Offset + SizeBytes > Storage.size()) return;
            std::memcpy(Storage.data() + Offset, Data, static_cast<size_t>(SizeBytes));
        }

    private:
        FRHIBufferDesc Desc;
        uint32 SlotIndex = 0;
        TArray<uint8> Storage;
    };

    class FWebGPUTexture final : public FRHITexture
    {
    public:
        FWebGPUTexture(const FRHITextureDesc& InDesc, uint32 InSlot)
            : Desc(InDesc), SlotIndex(InSlot)
        {
        }

        const FString& GetDebugName() const override { return Desc.DebugName; }
        const FRHITextureDesc& GetDesc() const override { return Desc; }
        uint32 GetBindlessIndex() const override { return SlotIndex; }
        uint32 GetBindlessUAVIndex() const override { return SlotIndex; }

    private:
        FRHITextureDesc Desc;
        uint32 SlotIndex = 0;
    };

    class FWebGPUSampler final : public FRHISampler
    {
    public:
        explicit FWebGPUSampler(uint32 InSlot)
            : Name("WebGPU_Sampler_" + std::to_string(InSlot)), SlotIndex(InSlot)
        {
        }

        const FString& GetDebugName() const override { return Name; }
        uint32 GetBindlessIndex() const override { return SlotIndex; }

    private:
        FString Name;
        uint32 SlotIndex = 0;
    };

    class FWebGPUShader final : public FRHIShader
    {
    public:
        FWebGPUShader(EShaderFrequency InFreq, TSpan<const uint8> InCode, FStringView InEntry, FStringView InName)
            : Freq(InFreq), Entry(InEntry), Name(InName), Bytecode(InCode.begin(), InCode.end())
        {
        }

        const FString& GetDebugName() const override { return Name; }
        EShaderFrequency GetFrequency() const override { return Freq; }
        const FString& GetEntryPoint() const override { return Entry; }
        const TArray<uint8>& GetBytecode() const { return Bytecode; }

    private:
        EShaderFrequency Freq;
        FString Entry;
        FString Name;
        TArray<uint8> Bytecode;
    };

    class FWebGPUGraphicsPSO final : public FRHIGraphicsPipelineState
    {
    public:
        explicit FWebGPUGraphicsPSO(const FRHIGraphicsPipelineDesc& InDesc) : Desc(InDesc) {}
        const FString& GetDebugName() const override { return Desc.DebugName; }
        const FRHIGraphicsPipelineDesc& GetDesc() const override { return Desc; }

    private:
        FRHIGraphicsPipelineDesc Desc;
    };

    class FWebGPUComputePSO final : public FRHIComputePipelineState
    {
    public:
        FWebGPUComputePSO(FRHIShaderRef InCS, FStringView InName) : CS(std::move(InCS)), Name(InName) {}
        const FString& GetDebugName() const override { return Name; }
        const FRHIShaderRef& GetComputeShader() const override { return CS; }

    private:
        FRHIShaderRef CS;
        FString Name;
    };

    class FWebGPUViewport final : public FRHIViewport
    {
    public:
        FWebGPUViewport(uint32 W, uint32 H) : Size(static_cast<int32>(W), static_cast<int32>(H))
        {
            RecreateTargets();
        }

        FIntPoint GetSize() const override { return Size; }

        void Resize(uint32 NewWidth, uint32 NewHeight) override
        {
            Size = FIntPoint(static_cast<int32>(std::max(1u, NewWidth)), static_cast<int32>(std::max(1u, NewHeight)));
            RecreateTargets();
        }

        FRHITextureRef GetCurrentBackBuffer() const override { return ColorTarget; }
        FRHITextureRef GetDepthTexture() const override { return DepthTarget; }

    private:
        void RecreateTargets()
        {
            FRHITextureDesc ColorDesc;
            ColorDesc.Width = static_cast<uint32>(Size.X);
            ColorDesc.Height = static_cast<uint32>(Size.Y);
            ColorDesc.Format = EPixelFormat::B8G8R8A8_SRGB;
            ColorDesc.Usage = ETextureUsageFlags::RenderTarget | ETextureUsageFlags::Sampled;
            ColorDesc.DebugName = "WebGPU_SwapchainColor";
            ColorTarget = std::make_shared<FWebGPUTexture>(ColorDesc, 0u);

            FRHITextureDesc DepthDesc;
            DepthDesc.Width = static_cast<uint32>(Size.X);
            DepthDesc.Height = static_cast<uint32>(Size.Y);
            DepthDesc.Format = EPixelFormat::D32_SFLOAT;
            DepthDesc.Usage = ETextureUsageFlags::DepthStencil | ETextureUsageFlags::Sampled;
            DepthDesc.DebugName = "WebGPU_Depth";
            DepthTarget = std::make_shared<FWebGPUTexture>(DepthDesc, 1u);
        }

        FIntPoint Size;
        FRHITextureRef ColorTarget;
        FRHITextureRef DepthTarget;
    };
}

FWebGPUDynamicRHI::FWebGPUDynamicRHI()
{
    Caps.DeviceName = "WebGPU (WEBGPU_PROFILE / Static BindGroup)";
    Caps.bDynamicRendering = true;
    Caps.bSynchronization2 = true;
    Caps.bTimelineSemaphore = false;
    Caps.bDescriptorIndexing = false; // Static BindGroups on WebGPU
    Caps.bBufferDeviceAddress = false;
    Caps.bMeshShader = false;
    Caps.bRayQuery = false;
    Caps.ApiVersionMajor = 1;
    Caps.ApiVersionMinor = 0;
}

FWebGPUDynamicRHI::~FWebGPUDynamicRHI()
{
    Shutdown();
}

bool FWebGPUDynamicRHI::Initialize(void* /*NativeSDLWindow*/, uint32 Width, uint32 Height, bool /*bEnableRHIThread*/)
{
    MainThreadIdHash = static_cast<uint32>(std::hash<std::thread::id>{}(std::this_thread::get_id()));
    Viewport = std::make_shared<FWebGPUViewport>(std::max(1u, Width), std::max(1u, Height));
    CompletedFrames = 0;
    ValidationErrors = 0;
    bInitialized = true;
    return true;
}

void FWebGPUDynamicRHI::Shutdown()
{
    Viewport.reset();
    bInitialized = false;
}

void FWebGPUDynamicRHI::WaitIdle()
{
}

FRHIBufferRef FWebGPUDynamicRHI::CreateBuffer(const FRHIBufferDesc& Desc, const void* InitialData)
{
    static uint32 NextSlot = 0;
    return std::make_shared<FWebGPUBuffer>(Desc, InitialData, NextSlot++);
}

FRHITextureRef FWebGPUDynamicRHI::CreateTexture2D(const FRHITextureDesc& Desc, const void* /*InitialData*/, uint64 /*DataSizeBytes*/)
{
    static uint32 NextSlot = 2;
    return std::make_shared<FWebGPUTexture>(Desc, NextSlot++);
}

FRHISamplerRef FWebGPUDynamicRHI::CreateSampler(const FRHISamplerDesc& /*Desc*/)
{
    static uint32 NextSlot = 0;
    return std::make_shared<FWebGPUSampler>(NextSlot++);
}

FRHIShaderRef FWebGPUDynamicRHI::CreateShader(EShaderFrequency Frequency, TSpan<const uint8> SpirvBytes, FStringView EntryPoint, FStringView DebugName)
{
    return std::make_shared<FWebGPUShader>(Frequency, SpirvBytes, EntryPoint, DebugName);
}

FRHIGraphicsPipelineStateRef FWebGPUDynamicRHI::CreateGraphicsPipelineState(const FRHIGraphicsPipelineDesc& Desc)
{
    return std::make_shared<FWebGPUGraphicsPSO>(Desc);
}

FRHIComputePipelineStateRef FWebGPUDynamicRHI::CreateComputePipelineState(const FRHIShaderRef& ComputeShader, FStringView DebugName)
{
    return std::make_shared<FWebGPUComputePSO>(ComputeShader, DebugName);
}

void FWebGPUDynamicRHI::BeginFrame_RHI(uint64 /*FrameNumber*/)
{
}

void FWebGPUDynamicRHI::SubmitCommandPacket(TUniquePtr<FRHICommandPacket> Packet, bool /*bPresent*/)
{
    // On WebGPU (Emscripten), command stream runs single-threaded on the browser main thread.
    (void)Packet;
    ++CompletedFrames;
}

void FWebGPUDynamicRHI::FlushRHIThread()
{
}
