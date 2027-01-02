#pragma once

#include "DynamicRHI.h"
#include <volk.h>
#include <vk_mem_alloc.h>

DECLARE_LOG_CATEGORY_EXTERN(LogVulkanRHI, Log);

class FVulkanBuffer final : public FRHIBuffer
{
public:
    VkBuffer Buffer = VK_NULL_HANDLE;
    VmaAllocation Allocation = VK_NULL_HANDLE;
    VmaAllocator Allocator = VK_NULL_HANDLE;
    uint64 SizeBytes = 0;
    uint64 DeviceAddress = 0;
    void* MappedPtr = nullptr;
    uint32 BindlessIndex = UINT32_MAX;
    EBufferUsageFlags Usage = EBufferUsageFlags::None;
    FString DebugName;

    FRHIMemoryHeapRef AliasedHeap;
    uint64 VmaAllocSizeBytes = 0;
    bool bOwnsBuffer = true;
    bool bOwnsAllocation = true;
    ~FVulkanBuffer() override;
    const FString& GetDebugName() const override { return DebugName; }
    uint64 GetSize() const override { return SizeBytes; }
    uint64 GetDeviceAddress() const override { return DeviceAddress; }
    void* GetMappedData() const override { return MappedPtr; }
    uint32 GetBindlessIndex() const override { return BindlessIndex; }
    void UpdateData(const void* Data, uint64 SizeBytes, uint64 Offset = 0) override;
};

class FVulkanMemoryHeap final : public FRHIMemoryHeap
{
public:
    VmaAllocation Allocation = VK_NULL_HANDLE;
    VmaAllocator Allocator = VK_NULL_HANDLE;
    uint64 SizeBytes = 0;
    uint64 Alignment = 65536;
    uint32 MemoryTypeBits = 0;
    uint64 VmaAllocSizeBytes = 0;
    FString DebugName;

    ~FVulkanMemoryHeap() override;
    const FString& GetDebugName() const override { return DebugName; }
    uint64 GetSizeBytes() const override { return SizeBytes; }
    uint64 GetAlignment() const override { return Alignment; }
    uint32 GetMemoryTypeBits() const override { return MemoryTypeBits; }
};

class FVulkanTexture final : public FRHITexture
{
public:
    VkImage Image = VK_NULL_HANDLE;
    VkImageView ImageView = VK_NULL_HANDLE;
    TArray<VkImageView> MipImageViews;
    TArray<uint32> MipBindlessUAVIndices;
    VmaAllocation Allocation = VK_NULL_HANDLE;
    VmaAllocator Allocator = VK_NULL_HANDLE;
    FRHIMemoryHeapRef AliasedHeap;
    uint64 VmaAllocSizeBytes = 0;
    bool bOwnsImage = true;
    bool bOwnsAllocation = true;
    bool bIsSwapchainImage = false;
    FRHITextureDesc Desc;
    uint32 BindlessIndex = UINT32_MAX;
    uint32 BindlessUAVIndex = UINT32_MAX;
    VkImageLayout CurrentLayout = VK_IMAGE_LAYOUT_UNDEFINED;

    ~FVulkanTexture() override;
    const FString& GetDebugName() const override { return Desc.DebugName; }
    const FRHITextureDesc& GetDesc() const override { return Desc; }
    uint32 GetBindlessIndex() const override { return BindlessIndex; }
    uint32 GetBindlessUAVIndex() const override { return BindlessUAVIndex; }
    uint32 GetMipBindlessUAVIndex(uint32 Mip) const override
    {
        return (Mip < MipBindlessUAVIndices.size()) ? MipBindlessUAVIndices[Mip] : BindlessUAVIndex;
    }
};

class FVulkanSampler final : public FRHISampler
{
public:
    VkSampler Sampler = VK_NULL_HANDLE;
    VkDevice Device = VK_NULL_HANDLE;
    uint32 BindlessIndex = UINT32_MAX;
    FString DebugName;

    ~FVulkanSampler() override;
    const FString& GetDebugName() const override { return DebugName; }
    uint32 GetBindlessIndex() const override { return BindlessIndex; }
};

class FVulkanShader final : public FRHIShader
{
public:
    VkShaderModule Module = VK_NULL_HANDLE;
    VkDevice Device = VK_NULL_HANDLE;
    EShaderFrequency Frequency = EShaderFrequency::Vertex;
    FString EntryPoint = "main";
    FString DebugName;
    uint32 ReflectedPushConstantBytes = 0;
    uint32 ReflectedDescriptorSetMask = 1u;

    ~FVulkanShader() override;
    const FString& GetDebugName() const override { return DebugName; }
    EShaderFrequency GetFrequency() const override { return Frequency; }
    const FString& GetEntryPoint() const override { return EntryPoint; }
    uint32 GetReflectedPushConstantSize() const override { return ReflectedPushConstantBytes; }
    uint32 GetReflectedDescriptorSetMask() const override { return ReflectedDescriptorSetMask; }
};

class FVulkanGraphicsPipelineState final : public FRHIGraphicsPipelineState
{
public:
    VkPipeline Pipeline = VK_NULL_HANDLE;
    VkPipelineLayout PipelineLayout = VK_NULL_HANDLE;
    VkShaderStageFlags PushConstantStageFlags = 0;
    uint32 PushConstantSizeBytes = 0;
    VkDevice Device = VK_NULL_HANDLE;
    FRHIGraphicsPipelineDesc Desc;

    ~FVulkanGraphicsPipelineState() override;
    const FString& GetDebugName() const override { return Desc.DebugName; }
    const FRHIGraphicsPipelineDesc& GetDesc() const override { return Desc; }
};

class FVulkanComputePipelineState final : public FRHIComputePipelineState
{
public:
    VkPipeline Pipeline = VK_NULL_HANDLE;
    VkPipelineLayout PipelineLayout = VK_NULL_HANDLE;
    VkShaderStageFlags PushConstantStageFlags = 0;
    uint32 PushConstantSizeBytes = 0;
    VkDevice Device = VK_NULL_HANDLE;
    FRHIShaderRef ComputeShader;
    FString DebugName;

    ~FVulkanComputePipelineState() override;
    const FString& GetDebugName() const override { return DebugName; }
    const FRHIShaderRef& GetComputeShader() const override { return ComputeShader; }
};

class FVulkanAccelerationStructure final : public FRHIAccelerationStructure
{
public:
    VkAccelerationStructureKHR Handle = VK_NULL_HANDLE;
    FRHIBufferRef StorageBuffer;
    uint64 DeviceAddress = 0;
    VkDevice Device = VK_NULL_HANDLE;
    bool bIsTLAS = false;
    bool bAllowUpdate = false;
    bool bPreferFastBuild = false;
    bool bOpaque = true;
    uint32 MaxPrimitiveCapacity = 0;
    uint32 VertexCount = 0;
    uint64 BuildScratchSize = 0;
    uint64 UpdateScratchSize = 0;
    FString DebugName;

    ~FVulkanAccelerationStructure() override;
    const FString& GetDebugName() const override { return DebugName; }
    uint64 GetDeviceAddress() const override { return DeviceAddress; }
    uint64 GetStorageSizeBytes() const override { return StorageBuffer ? StorageBuffer->GetSize() : 0ull; }
};

class FVulkanDynamicRHI;

class FVulkanViewport final : public FRHIViewport
{
public:
    FVulkanViewport(FVulkanDynamicRHI* InRHI, void* InSDLWindow, uint32 Width, uint32 Height);
    ~FVulkanViewport() override;

    FIntPoint GetSize() const override { return Size; }
    void Resize(uint32 NewWidth, uint32 NewHeight) override;
    bool NeedsResize() const override { return bNeedsResize.load(std::memory_order_acquire); }
    FRHITextureRef GetCurrentBackBuffer() const override;
    FRHITextureRef GetBackBufferByIndex(uint32 Index) const;
    FRHITextureRef GetDepthTexture() const override { return DepthTexture; }

    bool CreateSurfaceAndSwapchain(uint32 Width, uint32 Height);
    void DestroySwapchain();
    bool AcquireNextImage(VkSemaphore SignalSemaphore, uint32& OutImageIndex);
    bool Present(VkQueue Queue, VkSemaphore WaitSemaphore, uint32 ImageIndex);
    VkSemaphore GetRenderFinishedSemaphore(uint32 ImageIndex) const;

    VkSurfaceKHR Surface = VK_NULL_HANDLE;
    VkSwapchainKHR Swapchain = VK_NULL_HANDLE;
    VkFormat SwapchainFormat = VK_FORMAT_B8G8R8A8_SRGB;
    EPixelFormat SwapchainPixelFormat = EPixelFormat::B8G8R8A8_SRGB;
    TArray<TSharedPtr<FVulkanTexture>> BackBuffers;
    TArray<VkSemaphore> RenderFinishedSemaphores;
    TSharedPtr<FVulkanTexture> BackBufferProxy;
    TSharedPtr<FVulkanTexture> DepthTexture;
    std::atomic<uint32> CurrentImageIndex{ 0 };
    FIntPoint Size{ 1280, 720 };
    std::atomic<bool> bNeedsResize{ false };

private:
    FVulkanDynamicRHI* RHI = nullptr;
    void* SDLWindow = nullptr;
};

struct FDeferredDeletionEntry
{
    uint64 TimelineValue = 0;
    std::function<void()> DestroyFunc;
};

class FVulkanDynamicRHI final : public FDynamicRHI
{
public:
    bool Initialize(void* NativeSDLWindow, uint32 Width, uint32 Height, bool bEnableRHIThread) override;
    void Shutdown() override;
    void WaitIdle() override;

    const FRHIDeviceCapabilities& GetCapabilities() const override { return Capabilities; }
    FRHIViewportRef GetViewport() const override { return Viewport; }

    FRHIBufferRef CreateBuffer(const FRHIBufferDesc& Desc, const void* InitialData = nullptr) override;
    FRHITextureRef CreateTexture2D(const FRHITextureDesc& Desc, const void* InitialData = nullptr, uint64 DataSizeBytes = 0) override;
    bool GetTextureMemoryRequirements(const FRHITextureDesc& Desc, uint64& OutSize, uint64& OutAlignment, uint32& OutMemoryTypeBits) override;
    bool GetBufferMemoryRequirements(const FRHIBufferDesc& Desc, uint64& OutSize, uint64& OutAlignment, uint32& OutMemoryTypeBits) override;
    FRHIMemoryHeapRef CreateAliasingMemoryHeap(uint64 SizeBytes, uint64 Alignment, uint32 MemoryTypeBits, const FString& DebugName = "RDG_AliasHeap") override;
    FRHITextureRef CreateAliasedTexture2D(const FRHITextureDesc& Desc, const FRHIMemoryHeapRef& Heap, uint64 OffsetBytes) override;
    FRHIBufferRef CreateAliasedBuffer(const FRHIBufferDesc& Desc, const FRHIMemoryHeapRef& Heap, uint64 OffsetBytes) override;
    bool GetGpuMemoryHeapBudget(uint64& OutAllocatedBytes, uint64& OutUsageBytes) const override;
    bool GetMemoryStats(FRHIMemoryStats& OutStats) const override;
    bool ReadbackTexture2D(const FRHITextureRef& Texture, TArray<uint8>& OutRGBA8, ERHIAccess CurrentAccess = ERHIAccess::SRVGraphics) override;
    bool ReadbackTexture2DFloat4(const FRHITextureRef& Texture, TArray<float>& OutRGBA32F, ERHIAccess CurrentAccess = ERHIAccess::SRVGraphics) override;
    FRHISamplerRef CreateSampler(const FRHISamplerDesc& Desc) override;
    FRHIShaderRef CreateShader(EShaderFrequency Frequency, TSpan<const uint8> SpirvBytes, FStringView EntryPoint, FStringView DebugName) override;
    FRHIGraphicsPipelineStateRef CreateGraphicsPipelineState(const FRHIGraphicsPipelineDesc& Desc) override;
    FRHIComputePipelineStateRef CreateComputePipelineState(
        const FRHIShaderRef& ComputeShader,
        FStringView DebugName,
        TSpan<const FRHISpecializationConstant> SpecializationConstants = {}) override;

    FRHIAccelerationStructureRef BuildBottomLevelAS(const FRHIBLASGeometryDesc& Geom, FStringView DebugName) override;
    bool UpdateBottomLevelAS(const FRHIAccelerationStructureRef& ExistingBLAS, const FRHIBLASGeometryDesc& Geom) override;
    FRHIAccelerationStructureRef BuildTopLevelAS(TSpan<const FRHITLASInstanceDesc> Instances, FStringView DebugName) override;
    bool UpdateTopLevelAS(const FRHIAccelerationStructureRef& ExistingTLAS, TSpan<const FRHITLASInstanceDesc> Instances) override;
    uint64 SealPendingASBatch() override;
    void BindTopLevelAS(const FRHIAccelerationStructureRef& TLAS, uint32 Slot = 0) override;

    void BeginFrame_RHI(uint64 FrameNumber) override;
    void SubmitCommandPacket(TUniquePtr<FRHICommandPacket> Packet, bool bPresent = true) override;
    void FlushRHIThread() override;

    uint64 GetValidationErrorCount() const override { return ValidationErrors.load(std::memory_order_relaxed); }
    uint64 GetCompletedFramesCount() const override { return CompletedFrames.load(std::memory_order_relaxed); }
    uint32 GetRHIThreadIdHash() const override { return RHIThreadIdHash.load(std::memory_order_relaxed); }
    float GetPassGpuTimeMs(FStringView PassName) const override;
    bool TryGetPassGpuTimeMs(FStringView PassName, float& OutMs) const override;
    float GetLastFrameGpuTotalMs() const override;
    void HarvestCompletedTimestampsNow() override;
    uint64 GetRuntimeImmediateSubmitCount() const override { return RuntimeImmediateSubmitCount.load(std::memory_order_relaxed); }
    uint64 GetSteadyStateBufferCreateCount() const override { return SteadyStateBufferCreateCount.load(std::memory_order_relaxed); }
    uint64 GetSteadyStateASCreateCount() const override { return SteadyStateASCreateCount.load(std::memory_order_relaxed); }

    void DumpResourceSnapshotOnOOM(const char* ContextTag, uint64 FailedAllocBytes) const override;
    bool HasDedicatedAsyncComputeQueue() const override { return AsyncComputeQueue != VK_NULL_HANDLE && AsyncComputeQueueFamily != GraphicsQueueFamily; }
    void UpdateBindlessStorageBufferUsage(uint32 Slot, VkBuffer Buffer, uint64 Range, EBufferUsageFlags Usage);
    void EnqueueDeferredDeletion(std::function<void()> DestroyFunc);
    void FlushDeferredDeletions(bool bForceAll = false);

    // Public Vulkan handles for internal FVulkanViewport / helpers
    VkInstance Instance = VK_NULL_HANDLE;
    VkDebugUtilsMessengerEXT DebugMessenger = VK_NULL_HANDLE;
    VkPhysicalDevice PhysicalDevice = VK_NULL_HANDLE;
    VkDevice Device = VK_NULL_HANDLE;
    VkQueue GraphicsQueue = VK_NULL_HANDLE;
    uint32 GraphicsQueueFamily = 0;
    VkQueue AsyncComputeQueue = VK_NULL_HANDLE;
    uint32 AsyncComputeQueueFamily = UINT32_MAX;
    VkSemaphore AsyncComputeTimelineSemaphore = VK_NULL_HANDLE;
    VmaAllocator Allocator = VK_NULL_HANDLE;
    VkDescriptorSetLayout BindlessSetLayout = VK_NULL_HANDLE;
    VkDescriptorPool BindlessDescriptorPool = VK_NULL_HANDLE;
    VkDescriptorSet BindlessDescriptorSet = VK_NULL_HANDLE;
    VkDescriptorSetLayout ASSetLayout = VK_NULL_HANDLE;
    VkDescriptorPool ASDescriptorPool = VK_NULL_HANDLE;
    VkDescriptorSet PerFrameASDescriptorSets[GMaxFramesInFlight]{};
    VkAccelerationStructureKHR BoundTLASHandles[GMaxFramesInFlight]{};
    VkPipelineLayout SharedPipelineLayout = VK_NULL_HANDLE;
    VkPipelineCache PipelineCache = VK_NULL_HANDLE;
    uint32 MinASScratchAlignment = 256;
    bool bASUpdateAfterBind = false;
    std::atomic<uint64> LiveTextureAllocBytes{ 0 };
    std::atomic<uint64> LiveBufferAllocBytes{ 0 };
    std::atomic<uint64> LiveAliasedHeapAllocBytes{ 0 };
    std::atomic<uint64> LiveASStorageBytes{ 0 };

    struct FPipelineLayoutKey
    {
        uint32 DescriptorSetMask = 1u;
        uint32 PushConstantStageFlags = 0u;
        uint32 PushConstantSizeBytes = 0u;
        bool operator==(const FPipelineLayoutKey&) const = default;
    };
    struct FPipelineLayoutKeyHash
    {
        size_t operator()(const FPipelineLayoutKey& K) const noexcept
        {
            size_t H = static_cast<size_t>(K.DescriptorSetMask);
            H ^= static_cast<size_t>(K.PushConstantStageFlags) * 0x9e3779b97f4a7c15ull + (H << 6) + (H >> 2);
            H ^= static_cast<size_t>(K.PushConstantSizeBytes) * 0x9e3779b97f4a7c15ull + (H << 6) + (H >> 2);
            return H;
        }
    };
    mutable std::mutex PipelineLayoutCacheMutex;
    std::unordered_map<FPipelineLayoutKey, VkPipelineLayout, FPipelineLayoutKeyHash> PipelineLayoutCache;
    VkPipelineLayout GetOrCreateCompactPipelineLayout(uint32 DescriptorSetMask, VkShaderStageFlags PushStageFlags, uint32 PushConstantBytes);
    uint32 GetCachedPipelineLayoutCount() const;

    uint32 AllocateBindlessTextureSlot();
    uint32 AllocateBindlessSamplerSlot();
    uint32 AllocateBindlessStorageImageSlot();
    uint32 AllocateBindlessStorageBufferSlot();
    void FreeBindlessTextureSlot(uint32 Slot);
    void FreeBindlessSamplerSlot(uint32 Slot);
    void FreeBindlessStorageImageSlot(uint32 Slot);
    void FreeBindlessStorageBufferSlot(uint32 Slot);
    void UpdateBindlessTexture(uint32 Slot, VkImageView View, bool bIsDepth = false);
    void UpdateBindlessSampler(uint32 Slot, VkSampler Sampler);
    void UpdateBindlessStorageImage(uint32 Slot, VkImageView View);
    void UpdateBindlessStorageBuffer(uint32 Slot, VkBuffer Buffer, uint64 Range);
    void SetObjectDebugName(uint64 Handle, VkObjectType Type, const FString& Name) const;
    bool GetNativeVulkanHandles(void*& OutInstance, void*& OutPhysicalDevice, void*& OutDevice, void*& OutGetInstProcAddr, void*& OutGetDevProcAddr) const override
    {
        OutInstance = Instance;
        OutPhysicalDevice = PhysicalDevice;
        OutDevice = Device;
        OutGetInstProcAddr = reinterpret_cast<void*>(vkGetInstanceProcAddr);
        OutGetDevProcAddr = reinterpret_cast<void*>(vkGetDeviceProcAddr);
        return (Instance != VK_NULL_HANDLE && PhysicalDevice != VK_NULL_HANDLE && Device != VK_NULL_HANDLE);
    }
    bool GetNativeVulkanQueue(void*& OutGraphicsQueue, uint32& OutGraphicsQueueFamily) const override
    {
        OutGraphicsQueue = GraphicsQueue;
        OutGraphicsQueueFamily = GraphicsQueueFamily;
        return GraphicsQueue != VK_NULL_HANDLE;
    }
    bool GetNativeVulkanTextureView(const FRHITextureRef& Texture, void*& OutImageView) const override
    {
        OutImageView = nullptr;
        auto* VkTex = static_cast<FVulkanTexture*>(Texture.get());
        if (!VkTex || VkTex->ImageView == VK_NULL_HANDLE) return false;
        OutImageView = VkTex->ImageView;
        return true;
    }
    bool GetNativeVulkanTextureInfo(const FRHITextureRef& Texture, FRHINativeVulkanTextureInfo& OutInfo) const override
    {
        OutInfo = {};
        auto* VkTex = static_cast<FVulkanTexture*>(Texture.get());
        if (!VkTex || VkTex->Image == VK_NULL_HANDLE || VkTex->ImageView == VK_NULL_HANDLE) return false;
        OutInfo.Image     = VkTex->Image;
        OutInfo.ImageView = VkTex->ImageView;
        OutInfo.VkFormat  = static_cast<uint32>(ToVkFormat(VkTex->Desc.Format));
        OutInfo.Width     = VkTex->Desc.Width;
        OutInfo.Height    = VkTex->Desc.Height;
        return true;
    }
    void EnqueueNativeDeferredDeletion(std::function<void()> Fn) override
    {
        if (Fn) EnqueueDeferredDeletion(std::move(Fn));
    }

    static VkFormat ToVkFormat(EPixelFormat Format);
    static EPixelFormat FromVkFormat(VkFormat Format);

    std::atomic<uint64> ValidationErrors{ 0 };

private:
    struct FTimestampRecord
    {
        FString PassName;
        uint32 StartQuery = 0;
        uint32 EndQuery = 0;
    };

    struct FFrameSync
    {
        VkCommandPool CommandPool = VK_NULL_HANDLE;
        VkCommandBuffer CommandBuffer = VK_NULL_HANDLE;
        VkSemaphore ImageAvailableSemaphore = VK_NULL_HANDLE;
        VkQueryPool TimestampQueryPool = VK_NULL_HANDLE;
        uint32 NextQueryIndex = 0;
        uint32 FrameBeginQuery = UINT32_MAX;
        uint32 FrameEndQuery = UINT32_MAX;
        uint64 FrameNumber = 0;
        uint64 CalibGpuTick = 0;
        uint64 CalibCpuUs = 0;
        bool bHasCalibration = false;
        TArray<FTimestampRecord> PendingTimestamps;
        uint64 SubmittedTimelineValue = 0;
        VkBuffer StagingBuffer = VK_NULL_HANDLE;
        VmaAllocation StagingAllocation = VK_NULL_HANDLE;
        void* StagingMappedPtr = nullptr;
        uint64 StagingDeviceAddress = 0;
        uint64 StagingCapacity = 0;
        uint64 StagingHead = 0;
        FRHIBufferRef ASScratchBuffer;
        uint64 ASScratchHead = 0;
    };

    bool EnsureFrameStagingSpace(FFrameSync& Sync, uint64 NeededBytes, uint64 Alignment, uint64& OutOffset);
    bool EnsureFrameASScratchSpace(FFrameSync& Sync, uint64 NeededBytes, uint64 Alignment, uint64& OutDeviceAddress);

    struct FPendingASBuild
    {
        uint64 BatchId = 0;
        bool bIsTLAS = false;
        bool bIsUpdate = false;
        VkAccelerationStructureKHR DstHandle = VK_NULL_HANDLE;
        VkAccelerationStructureGeometryKHR Geom{};
        VkAccelerationStructureBuildGeometryInfoKHR BuildInfo{};
        uint32 PrimitiveCount = 0;
        uint64 RequiredScratchSize = 0;
        TArray<VkAccelerationStructureInstanceKHR> TLASInstancesCPU;
        TArray<FRHIBufferRef> KeepAliveBuffers;
        FRHIAccelerationStructureRef KeepAliveAS;
    };
    void FlushPendingASBuilds(VkCommandBuffer Cmd, FFrameSync& Sync, uint64 MaxBatchId);
    std::mutex PendingASMutex;
    uint64 CurrentASEpoch = 1;
    TArray<FPendingASBuild> PendingASBuilds;

    static constexpr uint32 GMaxTimestampQueriesPerFrame = 512;
    float TimestampPeriodNs = 1.0f;
    float LastFrameGpuTotalMs = 0.0f;
    bool bHasEXTCalibratedTimestamps = false;
    bool bUseKHRCalibratedTimestamps = false;
    bool bHasMemoryBudgetExt = false;
    bool SampleCalibratedTimestamps(uint64& OutGpuTicks, uint64& OutCpuUs) const;
    mutable std::mutex TimestampMutex;
    TMap<FString, float> PassGpuTimesMs;
    std::atomic<uint64> RuntimeImmediateSubmitCount{ 0 };
    std::atomic<uint64> SteadyStateBufferCreateCount{ 0 };
    std::atomic<uint64> SteadyStateASCreateCount{ 0 };
    std::mutex BindlessDescriptorMutex;

    struct FTexMemReqKey
    {
        uint32 Width = 0;
        uint32 Height = 0;
        uint32 MipLevels = 1;
        uint32 ArrayLayers = 1;
        EPixelFormat Format = EPixelFormat::Unknown;
        ETextureUsageFlags Usage = ETextureUsageFlags::None;
        bool operator==(const FTexMemReqKey& O) const = default;
    };
    struct FTexMemReqVal
    {
        uint64 Size = 0;
        uint64 Alignment = 0;
        uint32 MemoryTypeBits = 0;
    };
    mutable std::mutex TexMemReqMutex;
    TArray<std::pair<FTexMemReqKey, FTexMemReqVal>> TexMemReqCache;
    void FinalizeTextureViewsAndBindless(const TSharedPtr<FVulkanTexture>& Out, const FRHITextureDesc& Desc, bool bDepth, VkFormat VkFmt);

    struct FRHIJob
    {
        TUniquePtr<FRHICommandPacket> Packet;
        bool bPresent = false;
        uint64 FrameNumber = 0;
        uint64 FallbackASBatchId = 0;
        uint64 AssignedTimelineValue = 0;
    };
    void SignalSkippedJobTimeline(uint64 SignalVal);

    bool CreateInstance(void* SDLWindow);
    bool PickPhysicalDevice(VkSurfaceKHR TestSurface);
    bool CreateLogicalDevice();
    bool CreateBindlessResources();
    bool CreateFrameSyncObjects();
    void LoadPipelineCache();
    void SavePipelineCache();
    void StartRHIThread();
    void StopRHIThread();
    void RHIThreadLoop();
    void ExecuteJob_RHIThread(FRHIJob& Job);
    void RecordCommandPacket(VkCommandBuffer Cmd, const FRHICommandPacket& Packet, FFrameSync& Sync, uint32 AcquiredImageIndex);
    void ImmediateSubmit(const std::function<void(VkCommandBuffer)>& RecordFn);

    FRHIDeviceCapabilities Capabilities;
    TSharedPtr<FVulkanViewport> Viewport;
    FFrameSync FrameSyncs[GMaxFramesInFlight]{};
    VkSemaphore TimelineSemaphore = VK_NULL_HANDLE;
    VkCommandPool UploadCommandPool = VK_NULL_HANDLE;
    std::mutex UploadMutex;
    std::mutex GraphicsQueueMutex;

    std::atomic<uint64> NextTimelineValue{ 1 };
    std::atomic<uint64> CompletedFrames{ 0 };
    std::atomic<uint32> NextBindlessTextureSlot{ 0 };
    std::atomic<uint32> NextBindlessSamplerSlot{ 0 };
    std::atomic<uint32> NextBindlessStorageImageSlot{ 0 };
    std::atomic<uint32> NextBindlessStorageBufferSlot{ 0 };
    std::mutex BindlessSlotMutex;
    TArray<uint32> FreeBindlessTextureSlots;
    TArray<uint32> FreeBindlessSamplerSlots;
    TArray<uint32> FreeBindlessStorageImageSlots;
    TArray<uint32> FreeBindlessStorageBufferSlots;

    std::mutex DeletionMutex;
    TArray<FDeferredDeletionEntry> DeletionQueue;

    // RHI Thread state
    bool bUseRHIThread = true;
    std::atomic<bool> bStoppingRHI{ false };
    std::atomic<uint32> RHIThreadIdHash{ 0 };
    std::thread RHIThread;
    std::mutex JobMutex;
    std::condition_variable JobCv;
    std::condition_variable FlushCv;
    std::queue<FRHIJob> JobQueue;
    std::atomic<uint64> InFlightJobs{ 0 };
};
