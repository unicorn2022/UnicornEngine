#pragma once

#include "RHICommandList.h"
#include "Logging/LogMacros.h"

DECLARE_LOG_CATEGORY_EXTERN(LogRHI, Log);

struct FRHINativeVulkanTextureInfo
{
    void*  Image     = nullptr;
    void*  ImageView = nullptr;
    uint32 VkFormat  = 0;
    uint32 Width     = 0;
    uint32 Height    = 0;
};

struct FRHIMemoryStats
{
    bool bHasMemoryBudgetExt = false;
    uint64 DeviceLocalTotalBytes = 0;
    uint64 DeviceLocalBudgetBytes = 0;
    uint64 DeviceLocalUsageBytes = 0;
    uint64 VmaDeviceBlockBytes = 0;
    uint64 VmaDeviceAllocBytes = 0;
    uint64 HostVisibleUsageBytes = 0;
    uint64 HostVisibleBudgetBytes = 0;
    uint64 VmaHostAllocBytes = 0;
    uint64 LiveTextureBytes = 0;
    uint64 LiveBufferBytes = 0;
    uint64 LiveAliasedHeapBytes = 0;
    uint64 LiveASBytes = 0; // Subset of LiveBufferBytes
};

class FDynamicRHI
{
public:
    virtual ~FDynamicRHI() = default;

    virtual bool Initialize(void* NativeSDLWindow, uint32 Width, uint32 Height, bool bEnableRHIThread) = 0;
    virtual void Shutdown() = 0;
    virtual void WaitIdle() = 0;

    virtual const FRHIDeviceCapabilities& GetCapabilities() const = 0;
    virtual FRHIViewportRef GetViewport() const = 0;

    // Resource creation
    virtual FRHIBufferRef CreateBuffer(const FRHIBufferDesc& Desc, const void* InitialData = nullptr) = 0;
    virtual FRHITextureRef CreateTexture2D(const FRHITextureDesc& Desc, const void* InitialData = nullptr, uint64 DataSizeBytes = 0) = 0;
    virtual bool GetTextureMemoryRequirements(const FRHITextureDesc& /*Desc*/, uint64& /*OutSize*/, uint64& /*OutAlignment*/, uint32& /*OutMemoryTypeBits*/) { return false; }
    virtual bool GetBufferMemoryRequirements(const FRHIBufferDesc& /*Desc*/, uint64& /*OutSize*/, uint64& /*OutAlignment*/, uint32& /*OutMemoryTypeBits*/) { return false; }
    virtual FRHIMemoryHeapRef CreateAliasingMemoryHeap(uint64 /*SizeBytes*/, uint64 /*Alignment*/, uint32 /*MemoryTypeBits*/, const FString& /*DebugName*/ = "RDG_AliasHeap") { return nullptr; }
    virtual FRHITextureRef CreateAliasedTexture2D(const FRHITextureDesc& /*Desc*/, const FRHIMemoryHeapRef& /*Heap*/, uint64 /*OffsetBytes*/) { return nullptr; }
    virtual FRHIBufferRef CreateAliasedBuffer(const FRHIBufferDesc& /*Desc*/, const FRHIMemoryHeapRef& /*Heap*/, uint64 /*OffsetBytes*/) { return nullptr; }
    virtual bool GetGpuMemoryHeapBudget(uint64& /*OutAllocatedBytes*/, uint64& /*OutUsageBytes*/) const { return false; }
    virtual bool GetMemoryStats(FRHIMemoryStats& /*OutStats*/) const { return false; }
    virtual bool ReadbackTexture2D(const FRHITextureRef& /*Texture*/, TArray<uint8>& /*OutRGBA8*/, ERHIAccess /*CurrentAccess*/ = ERHIAccess::SRVGraphics) { return false; }
    virtual bool ReadbackTexture2DFloat4(const FRHITextureRef& /*Texture*/, TArray<float>& /*OutRGBA32F*/, ERHIAccess /*CurrentAccess*/ = ERHIAccess::SRVGraphics) { return false; }
    virtual FRHISamplerRef CreateSampler(const FRHISamplerDesc& Desc) = 0;
    virtual FRHIShaderRef CreateShader(EShaderFrequency Frequency, TSpan<const uint8> SpirvBytes, FStringView EntryPoint, FStringView DebugName) = 0;
    virtual FRHIGraphicsPipelineStateRef CreateGraphicsPipelineState(const FRHIGraphicsPipelineDesc& Desc) = 0;
    virtual FRHIComputePipelineStateRef CreateComputePipelineState(
        const FRHIShaderRef& ComputeShader,
        FStringView DebugName,
        TSpan<const FRHISpecializationConstant> SpecializationConstants = {}) = 0;

    // Optional hardware ray tracing acceleration structures (VK_KHR_acceleration_structure + VK_KHR_ray_query)
    virtual FRHIAccelerationStructureRef BuildBottomLevelAS(const FRHIBLASGeometryDesc& /*Geom*/, FStringView /*DebugName*/) { return nullptr; }
    virtual bool UpdateBottomLevelAS(const FRHIAccelerationStructureRef& /*ExistingBLAS*/, const FRHIBLASGeometryDesc& /*Geom*/) { return false; }
    virtual FRHIAccelerationStructureRef BuildTopLevelAS(TSpan<const FRHITLASInstanceDesc> /*Instances*/, FStringView /*DebugName*/) { return nullptr; }
    virtual bool UpdateTopLevelAS(const FRHIAccelerationStructureRef& /*ExistingTLAS*/, TSpan<const FRHITLASInstanceDesc> /*Instances*/) { return false; }
    virtual uint64 SealPendingASBatch() { return 0; }
    virtual void BindTopLevelAS(const FRHIAccelerationStructureRef& /*TLAS*/, uint32 /*Slot*/ = 0) {}

    // Frame execution (dispatches to RHI Thread when enabled)
    virtual void BeginFrame_RHI(uint64 FrameNumber) = 0;
    virtual void SubmitCommandPacket(TUniquePtr<FRHICommandPacket> Packet, bool bPresent = true) = 0;
    virtual void FlushRHIThread() = 0;

    virtual uint64 GetValidationErrorCount() const = 0;
    virtual uint64 GetCompletedFramesCount() const = 0;
    virtual uint32 GetRHIThreadIdHash() const = 0;
    virtual float GetPassGpuTimeMs(FStringView /*PassName*/) const { return 0.0f; }
    virtual bool TryGetPassGpuTimeMs(FStringView /*PassName*/, float& /*OutMs*/) const { return false; }
    virtual float GetLastFrameGpuTotalMs() const { return 0.0f; }
    virtual void HarvestCompletedTimestampsNow() {}
    virtual uint64 GetRuntimeImmediateSubmitCount() const { return 0; }
    virtual uint64 GetSteadyStateBufferCreateCount() const { return 0; }
    virtual uint64 GetSteadyStateASCreateCount() const { return 0; }
    virtual bool GetNativeVulkanHandles(void*& /*OutInstance*/, void*& /*OutPhysicalDevice*/, void*& /*OutDevice*/, void*& /*OutGetInstProcAddr*/, void*& /*OutGetDevProcAddr*/) const { return false; }
    virtual bool GetNativeVulkanQueue(void*& /*OutGraphicsQueue*/, uint32& /*OutGraphicsQueueFamily*/) const { return false; }
    virtual bool GetNativeVulkanTextureView(const FRHITextureRef& /*Texture*/, void*& /*OutImageView*/) const { return false; }
    virtual bool GetNativeVulkanTextureInfo(const FRHITextureRef& /*Texture*/, FRHINativeVulkanTextureInfo& /*OutInfo*/) const { return false; }
    virtual void EnqueueNativeDeferredDeletion(std::function<void()> Fn) { if (Fn) Fn(); }

    struct FRHIStagingSlice
    {
        FRHIBufferRef StagingBuffer;
        uint64 Offset = 0;
        void* MappedPtr = nullptr;
    };
    virtual FRHIStagingSlice AllocateFrameStaging(uint64 /*SizeBytes*/, uint32 /*Alignment*/ = 16u) { return {}; }
    virtual void DumpResourceSnapshotOnOOM(const char* /*ContextTag*/, uint64 /*FailedAllocBytes*/) const {}
    virtual bool HasDedicatedAsyncComputeQueue() const { return false; }
};

extern FDynamicRHI* GDynamicRHI;
