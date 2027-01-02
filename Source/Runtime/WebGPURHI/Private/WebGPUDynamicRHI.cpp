#include "WebGPUDynamicRHI.h"
#include "Logging/LogMacros.h"
#include <cstring>
#include <thread>

#if defined(__EMSCRIPTEN__) || (defined(UNICORN_HAS_WGPU_NATIVE) && UNICORN_HAS_WGPU_NATIVE)
#include <webgpu/webgpu.h>
#define UNICORN_WGPU_API_ACTIVE 1
#if defined(UNICORN_HAS_WGPU_NATIVE) && UNICORN_HAS_WGPU_NATIVE
#include <webgpu/wgpu.h>
#endif
#else
#define UNICORN_WGPU_API_ACTIVE 0
#endif

namespace
{
#if UNICORN_WGPU_API_ACTIVE
    static WGPUStringView ToWgpuStr(const char* S)
    {
        WGPUStringView V{};
        V.data = S;
        V.length = S ? std::strlen(S) : 0;
        return V;
    }

    static FString FromWgpuStr(WGPUStringView V)
    {
        if (!V.data || V.length == 0) return {};
        return FString(V.data, V.length);
    }

    static WGPUTextureFormat ToWgpuFormat(EPixelFormat Fmt)
    {
        switch (Fmt)
        {
        case EPixelFormat::R8G8B8A8_UNORM:     return WGPUTextureFormat_RGBA8Unorm;
        case EPixelFormat::R8G8B8A8_SRGB:      return WGPUTextureFormat_RGBA8UnormSrgb;
        case EPixelFormat::B8G8R8A8_SRGB:      return WGPUTextureFormat_BGRA8UnormSrgb;
        case EPixelFormat::R16G16_SFLOAT:      return WGPUTextureFormat_RG16Float;
        case EPixelFormat::R16G16B16A16_SFLOAT:return WGPUTextureFormat_RGBA16Float;
        case EPixelFormat::R32_SFLOAT:         return WGPUTextureFormat_R32Float;
        case EPixelFormat::D32_SFLOAT:         return WGPUTextureFormat_Depth32Float;
        default:                               return WGPUTextureFormat_RGBA8Unorm;
        }
    }

    static WGPUFilterMode ToWgpuFilter(ESamplerFilter F)
    {
        return (F == ESamplerFilter::Nearest) ? WGPUFilterMode_Nearest : WGPUFilterMode_Linear;
    }

    static WGPUMipmapFilterMode ToWgpuMipFilter(ESamplerFilter F)
    {
        return (F == ESamplerFilter::Nearest) ? WGPUMipmapFilterMode_Nearest : WGPUMipmapFilterMode_Linear;
    }

    static WGPUAddressMode ToWgpuAddressMode(ESamplerAddressMode M)
    {
        return (M == ESamplerAddressMode::ClampToEdge) ? WGPUAddressMode_ClampToEdge : WGPUAddressMode_Repeat;
    }

    static uint32 EstimatePixelBytes(EPixelFormat Fmt)
    {
        switch (Fmt)
        {
        case EPixelFormat::R8_UNORM:             return 1u;
        case EPixelFormat::R16G16B16A16_SFLOAT:  return 8u;
        case EPixelFormat::R16G16B16A16_UNORM:   return 8u;
        case EPixelFormat::R32G32B32A32_SFLOAT:  return 16u;
        default:                                 return 4u;
        }
    }

    struct FAdapterReqState
    {
        WGPUAdapter Adapter = nullptr;
        bool bDone = false;
    };

    struct FDeviceReqState
    {
        WGPUDevice Device = nullptr;
        bool bDone = false;
    };

    static void OnAdapterReady(WGPURequestAdapterStatus Status, WGPUAdapter Adapter, WGPUStringView Message, void* User1, void* /*User2*/)
    {
        auto* St = static_cast<FAdapterReqState*>(User1);
        if (Status == WGPURequestAdapterStatus_Success && Adapter)
        {
            St->Adapter = Adapter;
        }
        else if (Message.data && Message.length > 0)
        {
            UNICORN_LOG(LogRHI, Warning, "wgpuInstanceRequestAdapter 失败: %.*s", static_cast<int>(Message.length), Message.data);
        }
        St->bDone = true;
    }

    static void OnDeviceReady(WGPURequestDeviceStatus Status, WGPUDevice Device, WGPUStringView Message, void* User1, void* /*User2*/)
    {
        auto* St = static_cast<FDeviceReqState*>(User1);
        if (Status == WGPURequestDeviceStatus_Success && Device)
        {
            St->Device = Device;
        }
        else if (Message.data && Message.length > 0)
        {
            UNICORN_LOG(LogRHI, Warning, "wgpuAdapterRequestDevice 失败: %.*s", static_cast<int>(Message.length), Message.data);
        }
        St->bDone = true;
    }
#endif

    class FWebGPUBuffer final : public FRHIBuffer
    {
    public:
        FWebGPUBuffer(const FRHIBufferDesc& InDesc, const void* InitialData, uint32 InSlot, void* InDevice = nullptr, void* InQueue = nullptr)
            : Desc(InDesc)
            , SlotIndex(InSlot)
            , Storage(static_cast<size_t>(std::max<uint64>(1, InDesc.SizeBytes)), 0)
            , QueueHandle(InQueue)
        {
            if (InitialData && InDesc.SizeBytes > 0)
            {
                std::memcpy(Storage.data(), InitialData, static_cast<size_t>(InDesc.SizeBytes));
            }
#if UNICORN_WGPU_API_ACTIVE
            if (InDevice && InDesc.SizeBytes > 0)
            {
                WGPUBufferDescriptor BDesc{};
                BDesc.label = ToWgpuStr(InDesc.DebugName.c_str());
                BDesc.size = (InDesc.SizeBytes + 3ull) & ~3ull;
                BDesc.usage = WGPUBufferUsage_CopyDst | WGPUBufferUsage_CopySrc |
                              WGPUBufferUsage_Uniform | WGPUBufferUsage_Storage |
                              WGPUBufferUsage_Vertex | WGPUBufferUsage_Index | WGPUBufferUsage_Indirect;
                BDesc.mappedAtCreation = false;
                NativeBuf = wgpuDeviceCreateBuffer(static_cast<WGPUDevice>(InDevice), &BDesc);
                if (NativeBuf && InitialData && QueueHandle)
                {
                    const uint64 AlignedSz = (InDesc.SizeBytes + 3ull) & ~3ull;
                    wgpuQueueWriteBuffer(static_cast<WGPUQueue>(QueueHandle), static_cast<WGPUBuffer>(NativeBuf), 0, Storage.data(), static_cast<size_t>(AlignedSz));
                }
            }
#else
            (void)InDevice;
#endif
        }

        ~FWebGPUBuffer() override
        {
#if UNICORN_WGPU_API_ACTIVE
            if (NativeBuf)
            {
                wgpuBufferRelease(static_cast<WGPUBuffer>(NativeBuf));
                NativeBuf = nullptr;
            }
#endif
        }

        const FString& GetDebugName() const override { return Desc.DebugName; }
        uint64 GetSize() const override { return Desc.SizeBytes; }
        uint64 GetDeviceAddress() const override { return 0; }
        void* GetMappedData() const override { return const_cast<uint8*>(Storage.data()); }
        uint32 GetBindlessIndex() const override { return SlotIndex; }

        void UpdateData(const void* Data, uint64 SizeBytes, uint64 Offset) override
        {
            if (!Data || Offset + SizeBytes > Storage.size()) return;
            std::memcpy(Storage.data() + Offset, Data, static_cast<size_t>(SizeBytes));
#if UNICORN_WGPU_API_ACTIVE
            if (NativeBuf && QueueHandle)
            {
                const uint64 AlignedOff = Offset & ~3ull;
                const uint64 EndOff     = std::min<uint64>((Offset + SizeBytes + 3ull) & ~3ull, Storage.size() & ~3ull);
                if (EndOff > AlignedOff)
                {
                    wgpuQueueWriteBuffer(static_cast<WGPUQueue>(QueueHandle), static_cast<WGPUBuffer>(NativeBuf), AlignedOff, Storage.data() + AlignedOff, static_cast<size_t>(EndOff - AlignedOff));
                }
            }
#endif
        }

        bool HasNativeHandle() const { return NativeBuf != nullptr; }
        void* GetNativeBuffer() const { return NativeBuf; }

    private:
        FRHIBufferDesc Desc;
        uint32 SlotIndex = 0;
        TArray<uint8> Storage;
        void* NativeBuf = nullptr;
        void* QueueHandle = nullptr;
    };

    class FWebGPUTexture final : public FRHITexture
    {
    public:
        FWebGPUTexture(const FRHITextureDesc& InDesc, uint32 InSlot, void* InDevice = nullptr, void* InQueue = nullptr, const void* InitialData = nullptr, uint64 DataSizeBytes = 0)
            : Desc(InDesc), SlotIndex(InSlot)
        {
#if UNICORN_WGPU_API_ACTIVE
            if (InDevice && InDesc.Width > 0 && InDesc.Height > 0)
            {
                WGPUTextureDescriptor TDesc{};
                TDesc.label = ToWgpuStr(InDesc.DebugName.c_str());
                TDesc.dimension = WGPUTextureDimension_2D;
                TDesc.size = { InDesc.Width, InDesc.Height, std::max(1u, InDesc.Depth) };
                TDesc.mipLevelCount = std::max(1u, InDesc.MipLevels);
                TDesc.sampleCount = 1u;
                TDesc.format = ToWgpuFormat(InDesc.Format);
                TDesc.usage = WGPUTextureUsage_TextureBinding | WGPUTextureUsage_CopyDst | WGPUTextureUsage_CopySrc;
                const uint32 UsageBits = static_cast<uint32>(InDesc.Usage);
                if ((UsageBits & static_cast<uint32>(ETextureUsageFlags::RenderTarget)) != 0 ||
                    (UsageBits & static_cast<uint32>(ETextureUsageFlags::DepthStencil)) != 0)
                {
                    TDesc.usage |= WGPUTextureUsage_RenderAttachment;
                }
                if ((UsageBits & static_cast<uint32>(ETextureUsageFlags::Storage)) != 0 &&
                    InDesc.Format != EPixelFormat::D32_SFLOAT)
                {
                    TDesc.usage |= WGPUTextureUsage_StorageBinding;
                }
                NativeTex = wgpuDeviceCreateTexture(static_cast<WGPUDevice>(InDevice), &TDesc);
                if (NativeTex)
                {
                    NativeView = wgpuTextureCreateView(static_cast<WGPUTexture>(NativeTex), nullptr);
                    if (InitialData && DataSizeBytes > 0 && InQueue)
                    {
                        const uint32 Bpp = EstimatePixelBytes(InDesc.Format);
                        const uint32 BytesPerRow = InDesc.Width * Bpp;
                        const uint64 RequiredBytes = static_cast<uint64>(BytesPerRow) * InDesc.Height;
                        if (DataSizeBytes >= RequiredBytes)
                        {
                            WGPUTexelCopyTextureInfo Dst{};
                            Dst.texture = static_cast<WGPUTexture>(NativeTex);
                            Dst.mipLevel = 0;
                            Dst.origin = { 0, 0, 0 };
                            Dst.aspect = WGPUTextureAspect_All;

                            WGPUTexelCopyBufferLayout Layout{};
                            Layout.offset = 0;
                            Layout.bytesPerRow = BytesPerRow;
                            Layout.rowsPerImage = InDesc.Height;

                            WGPUExtent3D Extent{ InDesc.Width, InDesc.Height, 1u };
                            wgpuQueueWriteTexture(static_cast<WGPUQueue>(InQueue), &Dst, InitialData,
                                static_cast<size_t>(RequiredBytes), &Layout, &Extent);
                        }
                    }
                }
            }
#else
            (void)InDevice; (void)InQueue; (void)InitialData; (void)DataSizeBytes;
#endif
        }

        ~FWebGPUTexture() override
        {
#if UNICORN_WGPU_API_ACTIVE
            if (NativeView)
            {
                wgpuTextureViewRelease(static_cast<WGPUTextureView>(NativeView));
                NativeView = nullptr;
            }
            if (NativeTex)
            {
                wgpuTextureRelease(static_cast<WGPUTexture>(NativeTex));
                NativeTex = nullptr;
            }
#endif
        }

        const FString& GetDebugName() const override { return Desc.DebugName; }
        const FRHITextureDesc& GetDesc() const override { return Desc; }
        uint32 GetBindlessIndex() const override { return SlotIndex; }
        uint32 GetBindlessUAVIndex() const override { return SlotIndex; }
        bool HasNativeHandle() const { return NativeTex != nullptr; }
        void* GetNativeView() const { return NativeView; }

    private:
        FRHITextureDesc Desc;
        uint32 SlotIndex = 0;
        void* NativeTex = nullptr;
        void* NativeView = nullptr;
    };

    class FWebGPUSampler final : public FRHISampler
    {
    public:
        explicit FWebGPUSampler(const FRHISamplerDesc& InDesc, uint32 InSlot, void* InDevice = nullptr)
            : Name("WebGPU_Sampler_" + std::to_string(InSlot)), SlotIndex(InSlot)
        {
#if UNICORN_WGPU_API_ACTIVE
            if (InDevice)
            {
                WGPUSamplerDescriptor SDesc{};
                SDesc.label = ToWgpuStr(Name.c_str());
                SDesc.addressModeU = ToWgpuAddressMode(InDesc.AddressMode);
                SDesc.addressModeV = ToWgpuAddressMode(InDesc.AddressMode);
                SDesc.addressModeW = ToWgpuAddressMode(InDesc.AddressMode);
                SDesc.magFilter = ToWgpuFilter(InDesc.Filter);
                SDesc.minFilter = ToWgpuFilter(InDesc.Filter);
                SDesc.mipmapFilter = ToWgpuMipFilter(InDesc.Filter);
                SDesc.lodMaxClamp = 32.0f;
                SDesc.maxAnisotropy = static_cast<uint16_t>(std::clamp(static_cast<int>(InDesc.MaxAnisotropy), 1, 16));
                NativeSamp = wgpuDeviceCreateSampler(static_cast<WGPUDevice>(InDevice), &SDesc);
            }
#else
            (void)InDesc; (void)InDevice;
#endif
        }

        ~FWebGPUSampler() override
        {
#if UNICORN_WGPU_API_ACTIVE
            if (NativeSamp)
            {
                wgpuSamplerRelease(static_cast<WGPUSampler>(NativeSamp));
                NativeSamp = nullptr;
            }
#endif
        }

        const FString& GetDebugName() const override { return Name; }
        uint32 GetBindlessIndex() const override { return SlotIndex; }

    private:
        FString Name;
        uint32 SlotIndex = 0;
        void* NativeSamp = nullptr;
    };

    class FWebGPUShader final : public FRHIShader
    {
    public:
        FWebGPUShader(EShaderFrequency InFreq, TSpan<const uint8> InCode, FStringView InEntry, FStringView InName, void* InDevice = nullptr)
            : Freq(InFreq), Entry(InEntry), Name(InName), Bytecode(InCode.begin(), InCode.end())
        {
#if defined(UNICORN_HAS_WGPU_NATIVE) && UNICORN_HAS_WGPU_NATIVE
            if (InDevice && Bytecode.size() >= 4 && (Bytecode.size() % 4) == 0)
            {
                uint32 Magic = 0;
                std::memcpy(&Magic, Bytecode.data(), sizeof(Magic));
                if (Magic == 0x07230203u)
                {
                    WGPUShaderModuleDescriptorSpirV SDesc{};
                    SDesc.label = ToWgpuStr(Name.c_str());
                    SDesc.sourceSize = static_cast<uint32>(Bytecode.size() / 4);
                    SDesc.source = reinterpret_cast<const uint32*>(Bytecode.data());
                    NativeModule = wgpuDeviceCreateShaderModuleSpirV(static_cast<WGPUDevice>(InDevice), &SDesc);
                }
            }
#else
            (void)InDevice;
#endif
        }

        ~FWebGPUShader() override
        {
#if UNICORN_WGPU_API_ACTIVE
            if (NativeModule)
            {
                wgpuShaderModuleRelease(static_cast<WGPUShaderModule>(NativeModule));
                NativeModule = nullptr;
            }
#endif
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
        void* NativeModule = nullptr;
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
        FWebGPUViewport(uint32 W, uint32 H, void* InDevice)
            : Size(static_cast<int32>(W), static_cast<int32>(H)), DeviceHandle(InDevice)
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
            ColorTarget = std::make_shared<FWebGPUTexture>(ColorDesc, 0u, DeviceHandle);

            FRHITextureDesc DepthDesc;
            DepthDesc.Width = static_cast<uint32>(Size.X);
            DepthDesc.Height = static_cast<uint32>(Size.Y);
            DepthDesc.Format = EPixelFormat::D32_SFLOAT;
            DepthDesc.Usage = ETextureUsageFlags::DepthStencil | ETextureUsageFlags::Sampled;
            DepthDesc.DebugName = "WebGPU_Depth";
            DepthTarget = std::make_shared<FWebGPUTexture>(DepthDesc, 1u, DeviceHandle);
        }

        FIntPoint Size;
        void* DeviceHandle = nullptr;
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
    CompletedFrames = 0;
    ValidationErrors = 0;
    bUsingNativeWgpu = false;

#if UNICORN_WGPU_API_ACTIVE
    WGPUInstanceDescriptor InstDesc{};
    WGPUInstance Inst = wgpuCreateInstance(&InstDesc);
    if (Inst)
    {
        FAdapterReqState AState{};
        WGPURequestAdapterOptions Opts{};
        Opts.powerPreference = WGPUPowerPreference_HighPerformance;
        WGPURequestAdapterCallbackInfo ACb{};
        ACb.mode = WGPUCallbackMode_AllowSpontaneous;
        ACb.callback = OnAdapterReady;
        ACb.userdata1 = &AState;
        wgpuInstanceRequestAdapter(Inst, &Opts, ACb);

        if (AState.Adapter)
        {
            WGPUAdapterInfo Info{};
            if (wgpuAdapterGetInfo(AState.Adapter, &Info) == WGPUStatus_Success)
            {
                const FString DevStr = FromWgpuStr(Info.device);
                Caps.DeviceName = DevStr.empty() ? "wgpu-native (Hardware Adapter)" : ("wgpu-native: " + DevStr);
                wgpuAdapterInfoFreeMembers(Info);
            }

            FDeviceReqState DState{};
            WGPUDeviceDescriptor DevDesc{};
            DevDesc.label = ToWgpuStr("UnicornEngine_WebGPU_Device");
            WGPURequestDeviceCallbackInfo DCb{};
            DCb.mode = WGPUCallbackMode_AllowSpontaneous;
            DCb.callback = OnDeviceReady;
            DCb.userdata1 = &DState;
            wgpuAdapterRequestDevice(AState.Adapter, &DevDesc, DCb);

            if (DState.Device)
            {
                NativeInstance = Inst;
                NativeAdapter = AState.Adapter;
                NativeDevice = DState.Device;
                NativeQueue = wgpuDeviceGetQueue(DState.Device);
                bUsingNativeWgpu = (NativeQueue != nullptr);
                UNICORN_LOG(LogRHI, Display, "wgpu-native 初始化成功 | Adapter: %s", Caps.DeviceName.c_str());
            }
            else
            {
                wgpuAdapterRelease(AState.Adapter);
                wgpuInstanceRelease(Inst);
            }
        }
        else
        {
            wgpuInstanceRelease(Inst);
        }
    }
#endif

    Viewport = std::make_shared<FWebGPUViewport>(std::max(1u, Width), std::max(1u, Height), NativeDevice);
    bInitialized = true;
    return true;
}

void FWebGPUDynamicRHI::Shutdown()
{
    Viewport.reset();
#if UNICORN_WGPU_API_ACTIVE
    if (NativeQueue)
    {
        wgpuQueueRelease(static_cast<WGPUQueue>(NativeQueue));
        NativeQueue = nullptr;
    }
    if (NativeDevice)
    {
        wgpuDeviceRelease(static_cast<WGPUDevice>(NativeDevice));
        NativeDevice = nullptr;
    }
    if (NativeAdapter)
    {
        wgpuAdapterRelease(static_cast<WGPUAdapter>(NativeAdapter));
        NativeAdapter = nullptr;
    }
    if (NativeInstance)
    {
        wgpuInstanceRelease(static_cast<WGPUInstance>(NativeInstance));
        NativeInstance = nullptr;
    }
#endif
    NextBufferSlot = 0;
    NextTextureSlot = 2;
    NextSamplerSlot = 0;
    bUsingNativeWgpu = false;
    bInitialized = false;
}

void FWebGPUDynamicRHI::WaitIdle()
{
#if defined(UNICORN_HAS_WGPU_NATIVE) && UNICORN_HAS_WGPU_NATIVE
    if (NativeDevice)
    {
        wgpuDevicePoll(static_cast<WGPUDevice>(NativeDevice), true, nullptr);
    }
#endif
}

FRHIBufferRef FWebGPUDynamicRHI::CreateBuffer(const FRHIBufferDesc& Desc, const void* InitialData)
{
    return std::make_shared<FWebGPUBuffer>(Desc, InitialData, NextBufferSlot++, NativeDevice, NativeQueue);
}

FRHITextureRef FWebGPUDynamicRHI::CreateTexture2D(const FRHITextureDesc& Desc, const void* InitialData, uint64 DataSizeBytes)
{
    return std::make_shared<FWebGPUTexture>(Desc, NextTextureSlot++, NativeDevice, NativeQueue, InitialData, DataSizeBytes);
}

FRHISamplerRef FWebGPUDynamicRHI::CreateSampler(const FRHISamplerDesc& Desc)
{
    return std::make_shared<FWebGPUSampler>(Desc, NextSamplerSlot++, NativeDevice);
}

FRHIShaderRef FWebGPUDynamicRHI::CreateShader(EShaderFrequency Frequency, TSpan<const uint8> SpirvBytes, FStringView EntryPoint, FStringView DebugName)
{
    return std::make_shared<FWebGPUShader>(Frequency, SpirvBytes, EntryPoint, DebugName, NativeDevice);
}

FRHIGraphicsPipelineStateRef FWebGPUDynamicRHI::CreateGraphicsPipelineState(const FRHIGraphicsPipelineDesc& Desc)
{
    return std::make_shared<FWebGPUGraphicsPSO>(Desc);
}

FRHIComputePipelineStateRef FWebGPUDynamicRHI::CreateComputePipelineState(
    const FRHIShaderRef& ComputeShader,
    FStringView DebugName,
    TSpan<const FRHISpecializationConstant> /*SpecializationConstants*/)
{
    return std::make_shared<FWebGPUComputePSO>(ComputeShader, DebugName);
}

void FWebGPUDynamicRHI::BeginFrame_RHI(uint64 /*FrameNumber*/)
{
}

void FWebGPUDynamicRHI::SubmitCommandPacket(TUniquePtr<FRHICommandPacket> Packet, bool /*bPresent*/)
{
    // Replays CopyBuffer / RenderPass clear lifecycle onto WGPUCommandEncoder with non-blocking poll.
    // Full SPIR-V -> WGSL BindGroup draw/compute pipeline replay remains pending.
#if UNICORN_WGPU_API_ACTIVE
    if (NativeDevice && NativeQueue)
    {
        WGPUCommandEncoderDescriptor EncDesc{};
        EncDesc.label = ToWgpuStr("UnicornEngine_FrameEncoder");
        WGPUCommandEncoder Enc = wgpuDeviceCreateCommandEncoder(static_cast<WGPUDevice>(NativeDevice), &EncDesc);
        if (Enc)
        {
            if (Packet)
            {
                WGPURenderPassEncoder ActivePass = nullptr;
                Packet->ForEachCommand([&](ERHICommandType Type, const void* Payload) {
                    switch (Type)
                    {
                    case ERHICommandType::CopyBuffer:
                    {
                        const auto& C = *static_cast<const FRHICmdCopyBuffer*>(Payload);
                        if (!ActivePass && C.Src && C.Dst && C.SizeBytes > 0)
                        {
                            auto* Src = static_cast<FWebGPUBuffer*>(C.Src);
                            auto* Dst = static_cast<FWebGPUBuffer*>(C.Dst);
                            if (Src->GetNativeBuffer() && Dst->GetNativeBuffer())
                            {
                                wgpuCommandEncoderCopyBufferToBuffer(
                                    Enc,
                                    static_cast<WGPUBuffer>(Src->GetNativeBuffer()), C.SrcOffset,
                                    static_cast<WGPUBuffer>(Dst->GetNativeBuffer()), C.DstOffset,
                                    C.SizeBytes);
                            }
                        }
                        break;
                    }
                    case ERHICommandType::BeginRendering:
                    {
                        if (ActivePass) break;
                        const auto& C = *static_cast<const FRHICmdBeginRendering*>(Payload);
                        const auto* InlineColors = reinterpret_cast<const FRHICmdColorAttachment*>(&C + 1);
                        TArray<WGPURenderPassColorAttachment> ColorAtts;
                        ColorAtts.reserve(C.ColorAttachmentCount);
                        for (uint32 i = 0; i < C.ColorAttachmentCount; ++i)
                        {
                            const auto& Att = InlineColors[i];
                            auto* Tex = static_cast<FWebGPUTexture*>(Att.Texture);
                            if (!Tex || !Tex->GetNativeView()) continue;
                            WGPURenderPassColorAttachment CA{};
                            CA.view = static_cast<WGPUTextureView>(Tex->GetNativeView());
                            CA.depthSlice = WGPU_DEPTH_SLICE_UNDEFINED;
                            CA.loadOp = (Att.LoadOp == ELoadOp::Clear) ? WGPULoadOp_Clear : WGPULoadOp_Load;
                            CA.storeOp = (Att.StoreOp == EStoreOp::DontCare) ? WGPUStoreOp_Discard : WGPUStoreOp_Store;
                            CA.clearValue = { Att.ClearColor.R, Att.ClearColor.G, Att.ClearColor.B, Att.ClearColor.A };
                            ColorAtts.push_back(CA);
                        }
                        WGPURenderPassDepthStencilAttachment DepthAtt{};
                        bool bHasDepth = false;
                        if (C.DepthTexture)
                        {
                            auto* DTex = static_cast<FWebGPUTexture*>(C.DepthTexture);
                            if (DTex->GetNativeView())
                            {
                                DepthAtt.view = static_cast<WGPUTextureView>(DTex->GetNativeView());
                                DepthAtt.depthLoadOp = (C.DepthLoadOp == ELoadOp::Clear) ? WGPULoadOp_Clear : WGPULoadOp_Load;
                                DepthAtt.depthStoreOp = (C.DepthStoreOp == EStoreOp::DontCare) ? WGPUStoreOp_Discard : WGPUStoreOp_Store;
                                DepthAtt.depthClearValue = C.ClearDepth;
                                bHasDepth = true;
                            }
                        }
                        if (!ColorAtts.empty() || bHasDepth)
                        {
                            WGPURenderPassDescriptor RPDesc{};
                            RPDesc.colorAttachmentCount = ColorAtts.size();
                            RPDesc.colorAttachments = ColorAtts.empty() ? nullptr : ColorAtts.data();
                            RPDesc.depthStencilAttachment = bHasDepth ? &DepthAtt : nullptr;
                            ActivePass = wgpuCommandEncoderBeginRenderPass(Enc, &RPDesc);
                        }
                        break;
                    }
                    case ERHICommandType::EndRendering:
                    {
                        if (ActivePass)
                        {
                            wgpuRenderPassEncoderEnd(ActivePass);
                            wgpuRenderPassEncoderRelease(ActivePass);
                            ActivePass = nullptr;
                        }
                        break;
                    }
                    default:
                        break;
                    }
                });
                if (ActivePass)
                {
                    wgpuRenderPassEncoderEnd(ActivePass);
                    wgpuRenderPassEncoderRelease(ActivePass);
                }
            }
            WGPUCommandBufferDescriptor CmdDesc{};
            CmdDesc.label = ToWgpuStr("UnicornEngine_FrameCmd");
            WGPUCommandBuffer Cmd = wgpuCommandEncoderFinish(Enc, &CmdDesc);
            if (Cmd)
            {
                wgpuQueueSubmit(static_cast<WGPUQueue>(NativeQueue), 1, &Cmd);
                wgpuCommandBufferRelease(Cmd);
            }
            wgpuCommandEncoderRelease(Enc);
#if defined(UNICORN_HAS_WGPU_NATIVE) && UNICORN_HAS_WGPU_NATIVE
            wgpuDevicePoll(static_cast<WGPUDevice>(NativeDevice), false, nullptr);
#endif
        }
    }
#else
    (void)Packet;
#endif
    ++CompletedFrames;
}

void FWebGPUDynamicRHI::FlushRHIThread()
{
    WaitIdle();
}
