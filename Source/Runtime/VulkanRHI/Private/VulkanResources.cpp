#include "VulkanInternal.h"
#include <spirv_cross/spirv_reflect.hpp>

// ============================================================================
// Resource Destructors
// ============================================================================
FVulkanBuffer::~FVulkanBuffer()
{
    if (GDynamicRHI && Buffer != VK_NULL_HANDLE)
    {
        auto* VkRHI = static_cast<FVulkanDynamicRHI*>(GDynamicRHI);
        VkBuffer B = Buffer;
        VmaAllocation A = Allocation;
        VmaAllocator Alloc = Allocator;
        uint32 Slot = BindlessIndex;
        const bool bOwnBuf = bOwnsBuffer;
        const bool bOwnAlloc = bOwnsAllocation;
        const uint64 AllocSize = VmaAllocSizeBytes;
        FRHIMemoryHeapRef HeldHeap = std::move(AliasedHeap);
        VkRHI->EnqueueDeferredDeletion([VkRHI, Alloc, B, A, Slot, bOwnBuf, bOwnAlloc, AllocSize, HeldHeap = std::move(HeldHeap)]() mutable {
            if (bOwnBuf && B != VK_NULL_HANDLE)
            {
                if (bOwnAlloc && Alloc)
                {
                    vmaDestroyBuffer(Alloc, B, A);
                    if (GDynamicRHI == VkRHI && AllocSize > 0)
                    {
                        VkRHI->LiveBufferAllocBytes.fetch_sub(AllocSize, std::memory_order_relaxed);
                    }
                }
                else if (GDynamicRHI == VkRHI && VkRHI->Device != VK_NULL_HANDLE)
                {
                    vkDestroyBuffer(VkRHI->Device, B, nullptr);
                }
            }
            if (GDynamicRHI == VkRHI && VkRHI->Device != VK_NULL_HANDLE)
            {
                VkRHI->FreeBindlessStorageBufferSlot(Slot);
            }
            HeldHeap.reset();
        });
    }
}

void FVulkanBuffer::UpdateData(const void* Data, uint64 InSizeBytes, uint64 Offset)
{
    if (!Data || InSizeBytes == 0)
    {
        return;
    }
    if (!MappedPtr)
    {
        UNICORN_LOG(LogVulkanRHI, Error, "FVulkanBuffer::UpdateData 失败：缓冲 [%s] 未映射 (缺少 EBufferUsageFlags::CpuVisible)", DebugName.c_str());
        return;
    }
    checkf(Offset + InSizeBytes <= SizeBytes, "FVulkanBuffer::UpdateData overflow (%llu + %llu > %llu)",
        static_cast<unsigned long long>(Offset),
        static_cast<unsigned long long>(InSizeBytes),
        static_cast<unsigned long long>(SizeBytes));
    std::memcpy(static_cast<uint8*>(MappedPtr) + Offset, Data, static_cast<size_t>(InSizeBytes));
    if (Allocator && Allocation)
    {
        vmaFlushAllocation(Allocator, Allocation, Offset, InSizeBytes);
    }
}

FVulkanMemoryHeap::~FVulkanMemoryHeap()
{
    if (GDynamicRHI && Allocation != VK_NULL_HANDLE && Allocator != VK_NULL_HANDLE)
    {
        auto* VkRHI = static_cast<FVulkanDynamicRHI*>(GDynamicRHI);
        VmaAllocator VmaAlloc = Allocator;
        VmaAllocation Alloc = Allocation;
        const uint64 AllocSize = VmaAllocSizeBytes;
        VkRHI->EnqueueDeferredDeletion([VkRHI, VmaAlloc, Alloc, AllocSize]() {
            if (VmaAlloc != VK_NULL_HANDLE && Alloc != VK_NULL_HANDLE)
            {
                vmaFreeMemory(VmaAlloc, Alloc);
                if (GDynamicRHI == VkRHI && AllocSize > 0)
                {
                    VkRHI->LiveAliasedHeapAllocBytes.fetch_sub(AllocSize, std::memory_order_relaxed);
                }
            }
        });
    }
}

FVulkanTexture::~FVulkanTexture()
{
    if (GDynamicRHI && (ImageView != VK_NULL_HANDLE || !MipImageViews.empty() || (bOwnsImage && Image != VK_NULL_HANDLE)))
    {
        auto* VkRHI = static_cast<FVulkanDynamicRHI*>(GDynamicRHI);
        VkDevice Dev = VkRHI->Device;
        VkImageView View = ImageView;
        TArray<VkImageView> MipViews = std::move(MipImageViews);
        VkImage Img = bOwnsImage ? Image : VK_NULL_HANDLE;
        VmaAllocation Alloc = Allocation;
        VmaAllocator VmaAlloc = Allocator;
        bool bFreeAlloc = bOwnsAllocation;
        const uint64 AllocSize = VmaAllocSizeBytes;
        FRHIMemoryHeapRef HeldHeap = std::move(AliasedHeap);
        uint32 TexSlot = BindlessIndex;
        TArray<uint32> UavSlots = std::move(MipBindlessUAVIndices);
        uint32 FallbackUavSlot = UavSlots.empty() ? BindlessUAVIndex : UINT32_MAX;
        VkRHI->EnqueueDeferredDeletion([VkRHI, Dev, View, MipViews, Img, Alloc, VmaAlloc, bFreeAlloc, AllocSize, HeldHeap, TexSlot, UavSlots, FallbackUavSlot]() {
            if (Dev != VK_NULL_HANDLE)
            {
                for (VkImageView MV : MipViews)
                {
                    if (MV != VK_NULL_HANDLE)
                    {
                        vkDestroyImageView(Dev, MV, nullptr);
                    }
                }
                if (View != VK_NULL_HANDLE)
                {
                    vkDestroyImageView(Dev, View, nullptr);
                }
            }
            if (Img != VK_NULL_HANDLE)
            {
                if (bFreeAlloc && VmaAlloc != VK_NULL_HANDLE)
                {
                    vmaDestroyImage(VmaAlloc, Img, Alloc);
                    if (GDynamicRHI == VkRHI && AllocSize > 0)
                    {
                        VkRHI->LiveTextureAllocBytes.fetch_sub(AllocSize, std::memory_order_relaxed);
                    }
                }
                else if (Dev != VK_NULL_HANDLE)
                {
                    vkDestroyImage(Dev, Img, nullptr);
                }
            }
            (void)HeldHeap;
            if (GDynamicRHI == VkRHI && VkRHI->Device != VK_NULL_HANDLE)
            {
                VkRHI->FreeBindlessTextureSlot(TexSlot);
                for (uint32 UavSlot : UavSlots)
                {
                    VkRHI->FreeBindlessStorageImageSlot(UavSlot);
                }
                if (FallbackUavSlot != UINT32_MAX)
                {
                    VkRHI->FreeBindlessStorageImageSlot(FallbackUavSlot);
                }
            }
        });
    }
}

FVulkanSampler::~FVulkanSampler()
{
    if (GDynamicRHI && Sampler != VK_NULL_HANDLE)
    {
        auto* VkRHI = static_cast<FVulkanDynamicRHI*>(GDynamicRHI);
        VkDevice Dev = Device;
        VkSampler S = Sampler;
        uint32 Slot = BindlessIndex;
        VkRHI->EnqueueDeferredDeletion([VkRHI, Dev, S, Slot]() {
            if (Dev != VK_NULL_HANDLE && S != VK_NULL_HANDLE)
            {
                vkDestroySampler(Dev, S, nullptr);
            }
            if (GDynamicRHI == VkRHI && VkRHI->Device != VK_NULL_HANDLE)
            {
                VkRHI->FreeBindlessSamplerSlot(Slot);
            }
        });
    }
}

FVulkanShader::~FVulkanShader()
{
    if (Module != VK_NULL_HANDLE && Device != VK_NULL_HANDLE)
    {
        VkDevice Dev = Device;
        VkShaderModule Mod = Module;
        if (GDynamicRHI)
        {
            auto* VkRHI = static_cast<FVulkanDynamicRHI*>(GDynamicRHI);
            VkRHI->EnqueueDeferredDeletion([Dev, Mod]() {
                if (Dev != VK_NULL_HANDLE && Mod != VK_NULL_HANDLE)
                {
                    vkDestroyShaderModule(Dev, Mod, nullptr);
                }
            });
        }
        else
        {
            vkDestroyShaderModule(Dev, Mod, nullptr);
        }
        Module = VK_NULL_HANDLE;
    }
}

// ============================================================================
// Resource Creation & Readback
// ============================================================================
FRHIBufferRef FVulkanDynamicRHI::CreateBuffer(const FRHIBufferDesc& Desc, const void* InitialData)
{
    VkBufferUsageFlags Usage = VK_BUFFER_USAGE_TRANSFER_SRC_BIT;
    if (EnumHasAnyFlags(Desc.Usage, EBufferUsageFlags::VertexBuffer))        Usage |= VK_BUFFER_USAGE_VERTEX_BUFFER_BIT | VK_BUFFER_USAGE_TRANSFER_DST_BIT;
    if (EnumHasAnyFlags(Desc.Usage, EBufferUsageFlags::IndexBuffer))         Usage |= VK_BUFFER_USAGE_INDEX_BUFFER_BIT | VK_BUFFER_USAGE_TRANSFER_DST_BIT;
    if (EnumHasAnyFlags(Desc.Usage, EBufferUsageFlags::UniformBuffer))       Usage |= VK_BUFFER_USAGE_UNIFORM_BUFFER_BIT | VK_BUFFER_USAGE_TRANSFER_DST_BIT;
    if (EnumHasAnyFlags(Desc.Usage, EBufferUsageFlags::StorageBuffer))       Usage |= VK_BUFFER_USAGE_STORAGE_BUFFER_BIT | VK_BUFFER_USAGE_TRANSFER_DST_BIT;
    if (EnumHasAnyFlags(Desc.Usage, EBufferUsageFlags::IndirectBuffer))      Usage |= VK_BUFFER_USAGE_INDIRECT_BUFFER_BIT | VK_BUFFER_USAGE_TRANSFER_DST_BIT;
    if (EnumHasAnyFlags(Desc.Usage, EBufferUsageFlags::TransferSrc))         Usage |= VK_BUFFER_USAGE_TRANSFER_SRC_BIT;
    if (EnumHasAnyFlags(Desc.Usage, EBufferUsageFlags::TransferDst))         Usage |= VK_BUFFER_USAGE_TRANSFER_DST_BIT;
    if (EnumHasAnyFlags(Desc.Usage, EBufferUsageFlags::ShaderDeviceAddress))          Usage |= VK_BUFFER_USAGE_SHADER_DEVICE_ADDRESS_BIT;
    if (EnumHasAnyFlags(Desc.Usage, EBufferUsageFlags::AccelerationStructureInput))   Usage |= VK_BUFFER_USAGE_ACCELERATION_STRUCTURE_BUILD_INPUT_READ_ONLY_BIT_KHR | VK_BUFFER_USAGE_SHADER_DEVICE_ADDRESS_BIT | VK_BUFFER_USAGE_TRANSFER_DST_BIT;
    if (EnumHasAnyFlags(Desc.Usage, EBufferUsageFlags::AccelerationStructureStorage)) Usage |= VK_BUFFER_USAGE_ACCELERATION_STRUCTURE_STORAGE_BIT_KHR | VK_BUFFER_USAGE_SHADER_DEVICE_ADDRESS_BIT;
    if (EnumHasAnyFlags(Desc.Usage, EBufferUsageFlags::AccelerationStructureScratch)) Usage |= VK_BUFFER_USAGE_STORAGE_BUFFER_BIT | VK_BUFFER_USAGE_SHADER_DEVICE_ADDRESS_BIT;
    if (InitialData)                                                         Usage |= VK_BUFFER_USAGE_TRANSFER_DST_BIT;

    const bool bCpuVisible = EnumHasAnyFlags(Desc.Usage, EBufferUsageFlags::CpuVisible);

    VkBufferCreateInfo BufInfo{};
    BufInfo.sType = VK_STRUCTURE_TYPE_BUFFER_CREATE_INFO;
    BufInfo.size = Desc.SizeBytes;
    BufInfo.usage = Usage;
    BufInfo.sharingMode = VK_SHARING_MODE_EXCLUSIVE;

    VmaAllocationCreateInfo VmaInfo{};
    VmaInfo.usage = VMA_MEMORY_USAGE_AUTO;
    if (bCpuVisible)
    {
        if (EnumHasAnyFlags(Desc.Usage, EBufferUsageFlags::TransferDst) &&
            !EnumHasAnyFlags(Desc.Usage, EBufferUsageFlags::TransferSrc))
        {
            VmaInfo.flags = VMA_ALLOCATION_CREATE_HOST_ACCESS_RANDOM_BIT | VMA_ALLOCATION_CREATE_MAPPED_BIT;
        }
        else
        {
            VmaInfo.flags = VMA_ALLOCATION_CREATE_HOST_ACCESS_SEQUENTIAL_WRITE_BIT | VMA_ALLOCATION_CREATE_MAPPED_BIT;
        }
    }

    auto Out = std::make_shared<FVulkanBuffer>();
    Out->Allocator = Allocator;
    Out->SizeBytes = Desc.SizeBytes;
    Out->Usage = Desc.Usage;
    Out->DebugName = Desc.DebugName;

    VmaAllocationInfo ResultInfo{};
    const VkResult BufAllocRes = vmaCreateBuffer(Allocator, &BufInfo, &VmaInfo, &Out->Buffer, &Out->Allocation, &ResultInfo);
    if (BufAllocRes == VK_ERROR_OUT_OF_DEVICE_MEMORY || BufAllocRes == VK_ERROR_OUT_OF_HOST_MEMORY)
    {
        DumpResourceSnapshotOnOOM(Desc.DebugName.c_str(), Desc.SizeBytes);
        return nullptr;
    }
    check(BufAllocRes == VK_SUCCESS);
    Out->VmaAllocSizeBytes = ResultInfo.size;
    LiveBufferAllocBytes.fetch_add(ResultInfo.size, std::memory_order_relaxed);
    if (CompletedFrames.load(std::memory_order_relaxed) >= 5)
    {
        SteadyStateBufferCreateCount.fetch_add(1, std::memory_order_relaxed);
    }
    Out->MappedPtr = ResultInfo.pMappedData;

    if (EnumHasAnyFlags(Desc.Usage, EBufferUsageFlags::ShaderDeviceAddress) ||
        EnumHasAnyFlags(Desc.Usage, EBufferUsageFlags::AccelerationStructureInput) ||
        EnumHasAnyFlags(Desc.Usage, EBufferUsageFlags::AccelerationStructureStorage) ||
        EnumHasAnyFlags(Desc.Usage, EBufferUsageFlags::AccelerationStructureScratch))
    {
        VkBufferDeviceAddressInfo AddrInfo{};
        AddrInfo.sType = VK_STRUCTURE_TYPE_BUFFER_DEVICE_ADDRESS_INFO;
        AddrInfo.buffer = Out->Buffer;
        Out->DeviceAddress = vkGetBufferDeviceAddress(Device, &AddrInfo);
    }

    SetObjectDebugName(reinterpret_cast<uint64>(Out->Buffer), VK_OBJECT_TYPE_BUFFER, Desc.DebugName);

    if (InitialData)
    {
        if (bCpuVisible && Out->MappedPtr)
        {
            std::memcpy(Out->MappedPtr, InitialData, static_cast<size_t>(Desc.SizeBytes));
            vmaFlushAllocation(Allocator, Out->Allocation, 0, Desc.SizeBytes);
        }
        else
        {
            FRHIBufferDesc StagingDesc{ Desc.SizeBytes, 0, EBufferUsageFlags::TransferSrc | EBufferUsageFlags::CpuVisible, "TempStaging" };
            auto Staging = std::static_pointer_cast<FVulkanBuffer>(CreateBuffer(StagingDesc, InitialData));
            ImmediateSubmit([&](VkCommandBuffer Cmd) {
                VkBufferCopy Copy{};
                Copy.size = Desc.SizeBytes;
                vkCmdCopyBuffer(Cmd, Staging->Buffer, Out->Buffer, 1, &Copy);
            });
        }
    }

    if (EnumHasAnyFlags(Desc.Usage, EBufferUsageFlags::StorageBuffer))
    {
        Out->BindlessIndex = AllocateBindlessStorageBufferSlot();
        UpdateBindlessStorageBuffer(Out->BindlessIndex, Out->Buffer, Desc.SizeBytes);
    }

    return Out;
}

FRHITextureRef FVulkanDynamicRHI::CreateTexture2D(const FRHITextureDesc& Desc, const void* InitialData, uint64 DataSizeBytes)
{
    const VkFormat VkFmt = ToVkFormat(Desc.Format);
    const bool bDepth = VulkanInternal::IsDepthFormat(Desc.Format);

    VkImageUsageFlags Usage = 0;
    if (EnumHasAnyFlags(Desc.Usage, ETextureUsageFlags::Sampled))      Usage |= VK_IMAGE_USAGE_SAMPLED_BIT;
    if (EnumHasAnyFlags(Desc.Usage, ETextureUsageFlags::RenderTarget)) Usage |= VK_IMAGE_USAGE_COLOR_ATTACHMENT_BIT;
    if (EnumHasAnyFlags(Desc.Usage, ETextureUsageFlags::DepthStencil)) Usage |= VK_IMAGE_USAGE_DEPTH_STENCIL_ATTACHMENT_BIT;
    if (EnumHasAnyFlags(Desc.Usage, ETextureUsageFlags::Storage))      Usage |= VK_IMAGE_USAGE_STORAGE_BIT;
    if (EnumHasAnyFlags(Desc.Usage, ETextureUsageFlags::TransferSrc))  Usage |= VK_IMAGE_USAGE_TRANSFER_SRC_BIT;
    if (EnumHasAnyFlags(Desc.Usage, ETextureUsageFlags::TransferDst))  Usage |= VK_IMAGE_USAGE_TRANSFER_DST_BIT;
    if (InitialData)                                                   Usage |= VK_IMAGE_USAGE_TRANSFER_DST_BIT;

    uint32 ActualMips = Desc.MipLevels;
    const bool bGenerateMips = (InitialData && DataSizeBytes > 0 && Desc.MipLevels > 1 && !bDepth);
    if (bGenerateMips)
    {
        VkFormatProperties FmtProps{};
        vkGetPhysicalDeviceFormatProperties(PhysicalDevice, VkFmt, &FmtProps);
        const VkFormatFeatureFlags Required =
            VK_FORMAT_FEATURE_BLIT_SRC_BIT |
            VK_FORMAT_FEATURE_BLIT_DST_BIT |
            VK_FORMAT_FEATURE_SAMPLED_IMAGE_FILTER_LINEAR_BIT;
        if ((FmtProps.optimalTilingFeatures & Required) == Required)
        {
            Usage |= VK_IMAGE_USAGE_TRANSFER_SRC_BIT | VK_IMAGE_USAGE_TRANSFER_DST_BIT;
        }
        else
        {
            ActualMips = 1;
        }
    }

    VkImageCreateInfo ImgInfo{};
    ImgInfo.sType = VK_STRUCTURE_TYPE_IMAGE_CREATE_INFO;
    ImgInfo.imageType = VK_IMAGE_TYPE_2D;
    ImgInfo.format = VkFmt;
    ImgInfo.extent = { Desc.Width, Desc.Height, 1 };
    ImgInfo.mipLevels = ActualMips;
    ImgInfo.arrayLayers = 1;
    ImgInfo.samples = VK_SAMPLE_COUNT_1_BIT;
    ImgInfo.tiling = VK_IMAGE_TILING_OPTIMAL;
    ImgInfo.usage = Usage;
    ImgInfo.sharingMode = VK_SHARING_MODE_EXCLUSIVE;
    ImgInfo.initialLayout = VK_IMAGE_LAYOUT_UNDEFINED;

    VmaAllocationCreateInfo VmaInfo{};
    VmaInfo.usage = VMA_MEMORY_USAGE_AUTO;

    auto Out = std::make_shared<FVulkanTexture>();
    Out->Allocator = Allocator;
    Out->Desc = Desc;
    Out->Desc.MipLevels = ActualMips;
    Out->bOwnsImage = true;

    VmaAllocationInfo ResultInfo{};
    const VkResult ImgAllocRes = vmaCreateImage(Allocator, &ImgInfo, &VmaInfo, &Out->Image, &Out->Allocation, &ResultInfo);
    if (ImgAllocRes == VK_ERROR_OUT_OF_DEVICE_MEMORY || ImgAllocRes == VK_ERROR_OUT_OF_HOST_MEMORY)
    {
        DumpResourceSnapshotOnOOM(Desc.DebugName.c_str(), static_cast<uint64>(Desc.Width) * Desc.Height * 8ull);
        return nullptr;
    }
    check(ImgAllocRes == VK_SUCCESS);
    Out->VmaAllocSizeBytes = ResultInfo.size;
    LiveTextureAllocBytes.fetch_add(ResultInfo.size, std::memory_order_relaxed);

    VkImageViewCreateInfo ViewInfo{};
    ViewInfo.sType = VK_STRUCTURE_TYPE_IMAGE_VIEW_CREATE_INFO;
    ViewInfo.image = Out->Image;
    ViewInfo.viewType = VK_IMAGE_VIEW_TYPE_2D;
    ViewInfo.format = VkFmt;
    ViewInfo.subresourceRange = {
        bDepth ? static_cast<VkImageAspectFlags>(VK_IMAGE_ASPECT_DEPTH_BIT) : static_cast<VkImageAspectFlags>(VK_IMAGE_ASPECT_COLOR_BIT),
        0, ActualMips, 0, 1
    };
    check(vkCreateImageView(Device, &ViewInfo, nullptr, &Out->ImageView) == VK_SUCCESS);

    SetObjectDebugName(reinterpret_cast<uint64>(Out->Image), VK_OBJECT_TYPE_IMAGE, Desc.DebugName);

    if (InitialData && DataSizeBytes > 0)
    {
        FRHIBufferDesc StagingDesc{ DataSizeBytes, 0, EBufferUsageFlags::TransferSrc | EBufferUsageFlags::CpuVisible, "TempTexStaging" };
        auto Staging = std::static_pointer_cast<FVulkanBuffer>(CreateBuffer(StagingDesc, InitialData));

        ImmediateSubmit([&](VkCommandBuffer Cmd) {
            VkImageMemoryBarrier2 ToDst{};
            ToDst.sType = VK_STRUCTURE_TYPE_IMAGE_MEMORY_BARRIER_2;
            ToDst.srcStageMask = VK_PIPELINE_STAGE_2_TOP_OF_PIPE_BIT;
            ToDst.srcAccessMask = 0;
            ToDst.dstStageMask = VK_PIPELINE_STAGE_2_TRANSFER_BIT;
            ToDst.dstAccessMask = VK_ACCESS_2_TRANSFER_WRITE_BIT;
            ToDst.oldLayout = VK_IMAGE_LAYOUT_UNDEFINED;
            ToDst.newLayout = VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL;
            ToDst.image = Out->Image;
            ToDst.subresourceRange = { VK_IMAGE_ASPECT_COLOR_BIT, 0, ActualMips, 0, 1 };

            VkDependencyInfo Dep{};
            Dep.sType = VK_STRUCTURE_TYPE_DEPENDENCY_INFO;
            Dep.imageMemoryBarrierCount = 1;
            Dep.pImageMemoryBarriers = &ToDst;
            vkCmdPipelineBarrier2(Cmd, &Dep);

            VkBufferImageCopy Region{};
            Region.imageSubresource = { VK_IMAGE_ASPECT_COLOR_BIT, 0, 0, 1 };
            Region.imageExtent = { Desc.Width, Desc.Height, 1 };
            vkCmdCopyBufferToImage(Cmd, Staging->Buffer, Out->Image, VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL, 1, &Region);

            int32 MipW = static_cast<int32>(Desc.Width);
            int32 MipH = static_cast<int32>(Desc.Height);
            for (uint32 i = 1; i < ActualMips; ++i)
            {
                const int32 NextW = std::max(1, MipW / 2);
                const int32 NextH = std::max(1, MipH / 2);

                VkImageMemoryBarrier2 ToSrc{};
                ToSrc.sType = VK_STRUCTURE_TYPE_IMAGE_MEMORY_BARRIER_2;
                ToSrc.srcStageMask = VK_PIPELINE_STAGE_2_TRANSFER_BIT;
                ToSrc.srcAccessMask = VK_ACCESS_2_TRANSFER_WRITE_BIT;
                ToSrc.dstStageMask = VK_PIPELINE_STAGE_2_TRANSFER_BIT;
                ToSrc.dstAccessMask = VK_ACCESS_2_TRANSFER_READ_BIT;
                ToSrc.oldLayout = VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL;
                ToSrc.newLayout = VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL;
                ToSrc.image = Out->Image;
                ToSrc.subresourceRange = { VK_IMAGE_ASPECT_COLOR_BIT, i - 1, 1, 0, 1 };
                Dep.pImageMemoryBarriers = &ToSrc;
                vkCmdPipelineBarrier2(Cmd, &Dep);

                VkImageBlit Blit{};
                Blit.srcOffsets[0] = { 0, 0, 0 };
                Blit.srcOffsets[1] = { MipW, MipH, 1 };
                Blit.srcSubresource = { VK_IMAGE_ASPECT_COLOR_BIT, i - 1, 0, 1 };
                Blit.dstOffsets[0] = { 0, 0, 0 };
                Blit.dstOffsets[1] = { NextW, NextH, 1 };
                Blit.dstSubresource = { VK_IMAGE_ASPECT_COLOR_BIT, i, 0, 1 };
                vkCmdBlitImage(Cmd,
                    Out->Image, VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL,
                    Out->Image, VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL,
                    1, &Blit, VK_FILTER_LINEAR);

                VkImageMemoryBarrier2 PrevToRead{};
                PrevToRead.sType = VK_STRUCTURE_TYPE_IMAGE_MEMORY_BARRIER_2;
                PrevToRead.srcStageMask = VK_PIPELINE_STAGE_2_TRANSFER_BIT;
                PrevToRead.srcAccessMask = VK_ACCESS_2_TRANSFER_READ_BIT;
                PrevToRead.dstStageMask = VK_PIPELINE_STAGE_2_FRAGMENT_SHADER_BIT | VK_PIPELINE_STAGE_2_COMPUTE_SHADER_BIT;
                PrevToRead.dstAccessMask = VK_ACCESS_2_SHADER_SAMPLED_READ_BIT;
                PrevToRead.oldLayout = VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL;
                PrevToRead.newLayout = VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL;
                PrevToRead.image = Out->Image;
                PrevToRead.subresourceRange = { VK_IMAGE_ASPECT_COLOR_BIT, i - 1, 1, 0, 1 };
                Dep.pImageMemoryBarriers = &PrevToRead;
                vkCmdPipelineBarrier2(Cmd, &Dep);

                MipW = NextW;
                MipH = NextH;
            }

            VkImageMemoryBarrier2 ToRead{};
            ToRead.sType = VK_STRUCTURE_TYPE_IMAGE_MEMORY_BARRIER_2;
            ToRead.srcStageMask = VK_PIPELINE_STAGE_2_TRANSFER_BIT;
            ToRead.srcAccessMask = VK_ACCESS_2_TRANSFER_WRITE_BIT;
            ToRead.dstStageMask = VK_PIPELINE_STAGE_2_FRAGMENT_SHADER_BIT | VK_PIPELINE_STAGE_2_COMPUTE_SHADER_BIT;
            ToRead.dstAccessMask = VK_ACCESS_2_SHADER_SAMPLED_READ_BIT;
            ToRead.oldLayout = VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL;
            ToRead.newLayout = VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL;
            ToRead.image = Out->Image;
            ToRead.subresourceRange = { VK_IMAGE_ASPECT_COLOR_BIT, ActualMips - 1, 1, 0, 1 };

            Dep.pImageMemoryBarriers = &ToRead;
            vkCmdPipelineBarrier2(Cmd, &Dep);
        });
        Out->CurrentLayout = VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL;
    }

    if (EnumHasAnyFlags(Desc.Usage, ETextureUsageFlags::Sampled))
    {
        Out->BindlessIndex = AllocateBindlessTextureSlot();
        UpdateBindlessTexture(Out->BindlessIndex, Out->ImageView, bDepth);
    }

    if (EnumHasAnyFlags(Desc.Usage, ETextureUsageFlags::Storage) && !bDepth)
    {
        Out->MipImageViews.resize(Desc.MipLevels, VK_NULL_HANDLE);
        Out->MipBindlessUAVIndices.resize(Desc.MipLevels, UINT32_MAX);
        for (uint32 Mip = 0; Mip < Desc.MipLevels; ++Mip)
        {
            VkImageViewCreateInfo MipViewInfo{};
            MipViewInfo.sType = VK_STRUCTURE_TYPE_IMAGE_VIEW_CREATE_INFO;
            MipViewInfo.image = Out->Image;
            MipViewInfo.viewType = VK_IMAGE_VIEW_TYPE_2D;
            MipViewInfo.format = VkFmt;
            MipViewInfo.subresourceRange = { VK_IMAGE_ASPECT_COLOR_BIT, Mip, 1, 0, 1 };
            check(vkCreateImageView(Device, &MipViewInfo, nullptr, &Out->MipImageViews[Mip]) == VK_SUCCESS);

            const uint32 UavSlot = AllocateBindlessStorageImageSlot();
            UpdateBindlessStorageImage(UavSlot, Out->MipImageViews[Mip]);
            Out->MipBindlessUAVIndices[Mip] = UavSlot;
        }
        Out->BindlessUAVIndex = Out->MipBindlessUAVIndices[0];
    }

    return Out;
}

void FVulkanDynamicRHI::FinalizeTextureViewsAndBindless(const TSharedPtr<FVulkanTexture>& Out, const FRHITextureDesc& Desc, bool bDepth, VkFormat VkFmt)
{
    VkImageViewCreateInfo ViewInfo{};
    ViewInfo.sType = VK_STRUCTURE_TYPE_IMAGE_VIEW_CREATE_INFO;
    ViewInfo.image = Out->Image;
    ViewInfo.viewType = VK_IMAGE_VIEW_TYPE_2D;
    ViewInfo.format = VkFmt;
    ViewInfo.subresourceRange = {
        bDepth ? static_cast<VkImageAspectFlags>(VK_IMAGE_ASPECT_DEPTH_BIT) : static_cast<VkImageAspectFlags>(VK_IMAGE_ASPECT_COLOR_BIT),
        0, Out->Desc.MipLevels, 0, 1
    };
    check(vkCreateImageView(Device, &ViewInfo, nullptr, &Out->ImageView) == VK_SUCCESS);

    SetObjectDebugName(reinterpret_cast<uint64>(Out->Image), VK_OBJECT_TYPE_IMAGE, Desc.DebugName);

    if (EnumHasAnyFlags(Desc.Usage, ETextureUsageFlags::Sampled))
    {
        Out->BindlessIndex = AllocateBindlessTextureSlot();
        UpdateBindlessTexture(Out->BindlessIndex, Out->ImageView, bDepth);
    }

    if (EnumHasAnyFlags(Desc.Usage, ETextureUsageFlags::Storage) && !bDepth)
    {
        Out->MipImageViews.resize(Out->Desc.MipLevels, VK_NULL_HANDLE);
        Out->MipBindlessUAVIndices.resize(Out->Desc.MipLevels, UINT32_MAX);
        for (uint32 Mip = 0; Mip < Out->Desc.MipLevels; ++Mip)
        {
            VkImageViewCreateInfo MipViewInfo{};
            MipViewInfo.sType = VK_STRUCTURE_TYPE_IMAGE_VIEW_CREATE_INFO;
            MipViewInfo.image = Out->Image;
            MipViewInfo.viewType = VK_IMAGE_VIEW_TYPE_2D;
            MipViewInfo.format = VkFmt;
            MipViewInfo.subresourceRange = { VK_IMAGE_ASPECT_COLOR_BIT, Mip, 1, 0, 1 };
            check(vkCreateImageView(Device, &MipViewInfo, nullptr, &Out->MipImageViews[Mip]) == VK_SUCCESS);

            const uint32 UavSlot = AllocateBindlessStorageImageSlot();
            UpdateBindlessStorageImage(UavSlot, Out->MipImageViews[Mip]);
            Out->MipBindlessUAVIndices[Mip] = UavSlot;
        }
        Out->BindlessUAVIndex = Out->MipBindlessUAVIndices[0];
    }
}

static VkImageUsageFlags ToVkImageUsageFlags(ETextureUsageFlags InUsage)
{
    VkImageUsageFlags Usage = 0;
    if (EnumHasAnyFlags(InUsage, ETextureUsageFlags::Sampled))      Usage |= VK_IMAGE_USAGE_SAMPLED_BIT;
    if (EnumHasAnyFlags(InUsage, ETextureUsageFlags::RenderTarget)) Usage |= VK_IMAGE_USAGE_COLOR_ATTACHMENT_BIT;
    if (EnumHasAnyFlags(InUsage, ETextureUsageFlags::DepthStencil)) Usage |= VK_IMAGE_USAGE_DEPTH_STENCIL_ATTACHMENT_BIT;
    if (EnumHasAnyFlags(InUsage, ETextureUsageFlags::Storage))      Usage |= VK_IMAGE_USAGE_STORAGE_BIT;
    if (EnumHasAnyFlags(InUsage, ETextureUsageFlags::TransferSrc))  Usage |= VK_IMAGE_USAGE_TRANSFER_SRC_BIT;
    if (EnumHasAnyFlags(InUsage, ETextureUsageFlags::TransferDst))  Usage |= VK_IMAGE_USAGE_TRANSFER_DST_BIT;
    return Usage;
}

bool FVulkanDynamicRHI::GetTextureMemoryRequirements(const FRHITextureDesc& Desc, uint64& OutSize, uint64& OutAlignment, uint32& OutMemoryTypeBits)
{
    if (Device == VK_NULL_HANDLE || Desc.Width == 0 || Desc.Height == 0)
    {
        return false;
    }

    const uint32 Layers = std::max(1u, Desc.ArrayLayers);
    const FTexMemReqKey Key{ Desc.Width, Desc.Height, Desc.MipLevels, Layers, Desc.Format, Desc.Usage };
    {
        std::lock_guard Lock(TexMemReqMutex);
        for (const auto& [K, V] : TexMemReqCache)
        {
            if (K == Key)
            {
                OutSize = V.Size;
                OutAlignment = V.Alignment;
                OutMemoryTypeBits = V.MemoryTypeBits;
                return true;
            }
        }
    }

    VkImageCreateInfo ImgInfo{};
    ImgInfo.sType = VK_STRUCTURE_TYPE_IMAGE_CREATE_INFO;
    ImgInfo.flags = VK_IMAGE_CREATE_ALIAS_BIT;
    ImgInfo.imageType = VK_IMAGE_TYPE_2D;
    ImgInfo.format = ToVkFormat(Desc.Format);
    ImgInfo.extent = { Desc.Width, Desc.Height, 1 };
    ImgInfo.mipLevels = std::max(1u, Desc.MipLevels);
    ImgInfo.arrayLayers = std::max(1u, Desc.ArrayLayers);
    ImgInfo.samples = VK_SAMPLE_COUNT_1_BIT;
    ImgInfo.tiling = VK_IMAGE_TILING_OPTIMAL;
    ImgInfo.usage = ToVkImageUsageFlags(Desc.Usage);
    ImgInfo.sharingMode = VK_SHARING_MODE_EXCLUSIVE;
    ImgInfo.initialLayout = VK_IMAGE_LAYOUT_UNDEFINED;

    VkMemoryRequirements Reqs{};
    if (vkGetDeviceImageMemoryRequirements != nullptr)
    {
        VkDeviceImageMemoryRequirements DevImgReq{ VK_STRUCTURE_TYPE_DEVICE_IMAGE_MEMORY_REQUIREMENTS };
        DevImgReq.pCreateInfo = &ImgInfo;
        DevImgReq.planeAspect = VK_IMAGE_ASPECT_NONE;
        VkMemoryRequirements2 MemReq2{ VK_STRUCTURE_TYPE_MEMORY_REQUIREMENTS_2 };
        vkGetDeviceImageMemoryRequirements(Device, &DevImgReq, &MemReq2);
        Reqs = MemReq2.memoryRequirements;
    }
    else
    {
        VkImage TempImg = VK_NULL_HANDLE;
        if (vkCreateImage(Device, &ImgInfo, nullptr, &TempImg) != VK_SUCCESS) return false;
        vkGetImageMemoryRequirements(Device, TempImg, &Reqs);
        vkDestroyImage(Device, TempImg, nullptr);
    }

    OutSize = Reqs.size;
    OutAlignment = Reqs.alignment;
    OutMemoryTypeBits = Reqs.memoryTypeBits;

    {
        std::lock_guard Lock(TexMemReqMutex);
        TexMemReqCache.push_back({ Key, { OutSize, OutAlignment, OutMemoryTypeBits } });
    }
    return true;
}

FRHIMemoryHeapRef FVulkanDynamicRHI::CreateAliasingMemoryHeap(uint64 SizeBytes, uint64 Alignment, uint32 MemoryTypeBits, const FString& DebugName)
{
    if (Allocator == VK_NULL_HANDLE || SizeBytes == 0)
    {
        return nullptr;
    }

    VkMemoryRequirements MemReqs{};
    MemReqs.size = SizeBytes;
    MemReqs.alignment = std::max<uint64>(Alignment, 65536ull);
    MemReqs.memoryTypeBits = MemoryTypeBits;

    VmaAllocationCreateInfo VmaInfo{};
    VmaInfo.usage = VMA_MEMORY_USAGE_UNKNOWN;
    VmaInfo.flags = VMA_ALLOCATION_CREATE_CAN_ALIAS_BIT | VMA_ALLOCATION_CREATE_DEDICATED_MEMORY_BIT;
    VmaInfo.requiredFlags = VK_MEMORY_PROPERTY_DEVICE_LOCAL_BIT;

    auto Heap = std::make_shared<FVulkanMemoryHeap>();
    Heap->Allocator = Allocator;
    Heap->SizeBytes = SizeBytes;
    Heap->Alignment = MemReqs.alignment;
    Heap->MemoryTypeBits = MemoryTypeBits;
    Heap->DebugName = DebugName;

    VmaAllocationInfo ResultInfo{};
    const VkResult Res = vmaAllocateMemory(Allocator, &MemReqs, &VmaInfo, &Heap->Allocation, &ResultInfo);
    if (Res != VK_SUCCESS)
    {
        UNICORN_LOG(LogVulkanRHI, Warning, "CreateAliasingMemoryHeap 失败 (%s, %llu B, VkResult=%d)",
            DebugName.c_str(), static_cast<unsigned long long>(SizeBytes), static_cast<int>(Res));
        return nullptr;
    }
    Heap->VmaAllocSizeBytes = ResultInfo.size;
    LiveAliasedHeapAllocBytes.fetch_add(ResultInfo.size, std::memory_order_relaxed);
    return Heap;
}

FRHITextureRef FVulkanDynamicRHI::CreateAliasedTexture2D(const FRHITextureDesc& Desc, const FRHIMemoryHeapRef& Heap, uint64 OffsetBytes)
{
    if (!Heap || Allocator == VK_NULL_HANDLE || Device == VK_NULL_HANDLE)
    {
        return nullptr;
    }
    auto VkHeap = std::static_pointer_cast<FVulkanMemoryHeap>(Heap);
    const VkFormat VkFmt = ToVkFormat(Desc.Format);
    const bool bDepth = VulkanInternal::IsDepthFormat(Desc.Format);

    VkImageCreateInfo ImgInfo{};
    ImgInfo.sType = VK_STRUCTURE_TYPE_IMAGE_CREATE_INFO;
    ImgInfo.flags = VK_IMAGE_CREATE_ALIAS_BIT;
    ImgInfo.imageType = VK_IMAGE_TYPE_2D;
    ImgInfo.format = VkFmt;
    ImgInfo.extent = { Desc.Width, Desc.Height, 1 };
    ImgInfo.mipLevels = std::max(1u, Desc.MipLevels);
    ImgInfo.arrayLayers = std::max(1u, Desc.ArrayLayers);
    ImgInfo.samples = VK_SAMPLE_COUNT_1_BIT;
    ImgInfo.tiling = VK_IMAGE_TILING_OPTIMAL;
    ImgInfo.usage = ToVkImageUsageFlags(Desc.Usage);
    ImgInfo.sharingMode = VK_SHARING_MODE_EXCLUSIVE;
    ImgInfo.initialLayout = VK_IMAGE_LAYOUT_UNDEFINED;

    auto Out = std::make_shared<FVulkanTexture>();
    Out->Allocator = Allocator;
    Out->Desc = Desc;
    Out->Desc.MipLevels = ImgInfo.mipLevels;
    Out->bOwnsImage = true;
    Out->bOwnsAllocation = false;
    Out->AliasedHeap = Heap;

    const VkResult Res = vmaCreateAliasingImage2(Allocator, VkHeap->Allocation, OffsetBytes, &ImgInfo, &Out->Image);
    if (Res != VK_SUCCESS)
    {
        UNICORN_LOG(LogVulkanRHI, Warning, "vmaCreateAliasingImage2 失败 (%s, offset=%llu, VkResult=%d)",
            Desc.DebugName.c_str(), static_cast<unsigned long long>(OffsetBytes), static_cast<int>(Res));
        return nullptr;
    }

    FinalizeTextureViewsAndBindless(Out, Desc, bDepth, VkFmt);
    return Out;
}

bool FVulkanDynamicRHI::GetBufferMemoryRequirements(const FRHIBufferDesc& Desc, uint64& OutSize, uint64& OutAlignment, uint32& OutMemoryTypeBits)
{
    if (Device == VK_NULL_HANDLE || Desc.SizeBytes == 0)
    {
        return false;
    }

    VkBufferUsageFlags VkUsage = VK_BUFFER_USAGE_TRANSFER_SRC_BIT;
    if (EnumHasAnyFlags(Desc.Usage, EBufferUsageFlags::VertexBuffer))   VkUsage |= VK_BUFFER_USAGE_VERTEX_BUFFER_BIT;
    if (EnumHasAnyFlags(Desc.Usage, EBufferUsageFlags::IndexBuffer))    VkUsage |= VK_BUFFER_USAGE_INDEX_BUFFER_BIT;
    if (EnumHasAnyFlags(Desc.Usage, EBufferUsageFlags::UniformBuffer))  VkUsage |= VK_BUFFER_USAGE_UNIFORM_BUFFER_BIT;
    if (EnumHasAnyFlags(Desc.Usage, EBufferUsageFlags::StorageBuffer))  VkUsage |= VK_BUFFER_USAGE_STORAGE_BUFFER_BIT;
    if (EnumHasAnyFlags(Desc.Usage, EBufferUsageFlags::IndirectBuffer)) VkUsage |= VK_BUFFER_USAGE_INDIRECT_BUFFER_BIT;
    if (EnumHasAnyFlags(Desc.Usage, EBufferUsageFlags::TransferSrc))    VkUsage |= VK_BUFFER_USAGE_TRANSFER_SRC_BIT;
    if (EnumHasAnyFlags(Desc.Usage, EBufferUsageFlags::TransferDst))    VkUsage |= VK_BUFFER_USAGE_TRANSFER_DST_BIT;
    if (Capabilities.bBufferDeviceAddress && EnumHasAnyFlags(Desc.Usage, EBufferUsageFlags::ShaderDeviceAddress))
    {
        VkUsage |= VK_BUFFER_USAGE_SHADER_DEVICE_ADDRESS_BIT;
    }

    VkBufferCreateInfo BufInfo{};
    BufInfo.sType = VK_STRUCTURE_TYPE_BUFFER_CREATE_INFO;
    BufInfo.size = Desc.SizeBytes;
    BufInfo.usage = VkUsage;
    BufInfo.sharingMode = VK_SHARING_MODE_EXCLUSIVE;

    VkMemoryRequirements Reqs{};
    if (vkGetDeviceBufferMemoryRequirements != nullptr)
    {
        VkDeviceBufferMemoryRequirements DevBufReq{ VK_STRUCTURE_TYPE_DEVICE_BUFFER_MEMORY_REQUIREMENTS };
        DevBufReq.pCreateInfo = &BufInfo;
        VkMemoryRequirements2 MemReq2{ VK_STRUCTURE_TYPE_MEMORY_REQUIREMENTS_2 };
        vkGetDeviceBufferMemoryRequirements(Device, &DevBufReq, &MemReq2);
        Reqs = MemReq2.memoryRequirements;
    }
    else
    {
        VkBuffer TempBuf = VK_NULL_HANDLE;
        if (vkCreateBuffer(Device, &BufInfo, nullptr, &TempBuf) != VK_SUCCESS) return false;
        vkGetBufferMemoryRequirements(Device, TempBuf, &Reqs);
        vkDestroyBuffer(Device, TempBuf, nullptr);
    }

    OutSize = Reqs.size;
    OutAlignment = Reqs.alignment;
    OutMemoryTypeBits = Reqs.memoryTypeBits;
    return true;
}

FRHIBufferRef FVulkanDynamicRHI::CreateAliasedBuffer(const FRHIBufferDesc& Desc, const FRHIMemoryHeapRef& Heap, uint64 OffsetBytes)
{
    if (!Heap || Allocator == VK_NULL_HANDLE || Device == VK_NULL_HANDLE || Desc.SizeBytes == 0)
    {
        return nullptr;
    }
    auto VkHeap = std::static_pointer_cast<FVulkanMemoryHeap>(Heap);

    VkBufferUsageFlags VkUsage = VK_BUFFER_USAGE_TRANSFER_SRC_BIT;
    if (EnumHasAnyFlags(Desc.Usage, EBufferUsageFlags::VertexBuffer))   VkUsage |= VK_BUFFER_USAGE_VERTEX_BUFFER_BIT;
    if (EnumHasAnyFlags(Desc.Usage, EBufferUsageFlags::IndexBuffer))    VkUsage |= VK_BUFFER_USAGE_INDEX_BUFFER_BIT;
    if (EnumHasAnyFlags(Desc.Usage, EBufferUsageFlags::UniformBuffer))  VkUsage |= VK_BUFFER_USAGE_UNIFORM_BUFFER_BIT;
    if (EnumHasAnyFlags(Desc.Usage, EBufferUsageFlags::StorageBuffer))  VkUsage |= VK_BUFFER_USAGE_STORAGE_BUFFER_BIT;
    if (EnumHasAnyFlags(Desc.Usage, EBufferUsageFlags::IndirectBuffer)) VkUsage |= VK_BUFFER_USAGE_INDIRECT_BUFFER_BIT;
    if (EnumHasAnyFlags(Desc.Usage, EBufferUsageFlags::TransferSrc))    VkUsage |= VK_BUFFER_USAGE_TRANSFER_SRC_BIT;
    if (EnumHasAnyFlags(Desc.Usage, EBufferUsageFlags::TransferDst))    VkUsage |= VK_BUFFER_USAGE_TRANSFER_DST_BIT;
    if (Capabilities.bBufferDeviceAddress && EnumHasAnyFlags(Desc.Usage, EBufferUsageFlags::ShaderDeviceAddress))
    {
        VkUsage |= VK_BUFFER_USAGE_SHADER_DEVICE_ADDRESS_BIT;
    }

    VkBufferCreateInfo BufInfo{};
    BufInfo.sType = VK_STRUCTURE_TYPE_BUFFER_CREATE_INFO;
    BufInfo.size = Desc.SizeBytes;
    BufInfo.usage = VkUsage;
    BufInfo.sharingMode = VK_SHARING_MODE_EXCLUSIVE;

    auto Out = std::make_shared<FVulkanBuffer>();
    Out->Allocator = Allocator;
    Out->SizeBytes = Desc.SizeBytes;
    Out->Usage = Desc.Usage;
    Out->DebugName = Desc.DebugName;
    Out->bOwnsBuffer = true;
    Out->bOwnsAllocation = false;
    Out->AliasedHeap = Heap;

    const VkResult Res = vmaCreateAliasingBuffer2(Allocator, VkHeap->Allocation, OffsetBytes, &BufInfo, &Out->Buffer);
    if (Res != VK_SUCCESS)
    {
        UNICORN_LOG(LogVulkanRHI, Warning, "vmaCreateAliasingBuffer2 失败 (%s, offset=%llu, VkResult=%d)",
            Desc.DebugName.c_str(), static_cast<unsigned long long>(OffsetBytes), static_cast<int>(Res));
        return nullptr;
    }

    if (Capabilities.bBufferDeviceAddress && EnumHasAnyFlags(Desc.Usage, EBufferUsageFlags::ShaderDeviceAddress))
    {
        VkBufferDeviceAddressInfo AddrInfo{};
        AddrInfo.sType = VK_STRUCTURE_TYPE_BUFFER_DEVICE_ADDRESS_INFO;
        AddrInfo.buffer = Out->Buffer;
        Out->DeviceAddress = vkGetBufferDeviceAddress(Device, &AddrInfo);
    }

    if (EnumHasAnyFlags(Desc.Usage, EBufferUsageFlags::StorageBuffer))
    {
        Out->BindlessIndex = AllocateBindlessStorageBufferSlot();
        UpdateBindlessStorageBuffer(Out->BindlessIndex, Out->Buffer, Desc.SizeBytes);
    }

    SetObjectDebugName(reinterpret_cast<uint64>(Out->Buffer), VK_OBJECT_TYPE_BUFFER, Desc.DebugName);
    return Out;
}

bool FVulkanDynamicRHI::GetGpuMemoryHeapBudget(uint64& OutAllocatedBytes, uint64& OutUsageBytes) const
{
    OutAllocatedBytes = 0;
    OutUsageBytes = 0;
    if (Allocator == VK_NULL_HANDLE || PhysicalDevice == VK_NULL_HANDLE)
    {
        return false;
    }

    VkPhysicalDeviceMemoryProperties MemProps{};
    vkGetPhysicalDeviceMemoryProperties(PhysicalDevice, &MemProps);

    VmaBudget Budgets[VK_MAX_MEMORY_HEAPS]{};
    vmaGetHeapBudgets(Allocator, Budgets);

    for (uint32 i = 0; i < MemProps.memoryHeapCount; ++i)
    {
        if ((MemProps.memoryHeaps[i].flags & VK_MEMORY_HEAP_DEVICE_LOCAL_BIT) != 0)
        {
            OutAllocatedBytes += Budgets[i].statistics.allocationBytes;
            OutUsageBytes += Budgets[i].usage;
        }
    }
    return true;
}

bool FVulkanDynamicRHI::GetMemoryStats(FRHIMemoryStats& OutStats) const
{
    OutStats = {};
    if (Allocator == VK_NULL_HANDLE || PhysicalDevice == VK_NULL_HANDLE)
    {
        return false;
    }

    VkPhysicalDeviceMemoryProperties MemProps{};
    VkPhysicalDeviceMemoryBudgetPropertiesEXT BudgetProps{};
    BudgetProps.sType = VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_MEMORY_BUDGET_PROPERTIES_EXT;
    bool bGotExtBudget = false;
#ifdef VK_EXT_memory_budget
    if (bHasMemoryBudgetExt && vkGetPhysicalDeviceMemoryProperties2 != nullptr)
    {
        VkPhysicalDeviceMemoryProperties2 Props2{};
        Props2.sType = VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_MEMORY_PROPERTIES_2;
        Props2.pNext = &BudgetProps;
        vkGetPhysicalDeviceMemoryProperties2(PhysicalDevice, &Props2);
        MemProps = Props2.memoryProperties;
        bGotExtBudget = true;
    }
#endif
    if (!bGotExtBudget)
    {
        vkGetPhysicalDeviceMemoryProperties(PhysicalDevice, &MemProps);
    }

    VmaBudget Budgets[VK_MAX_MEMORY_HEAPS]{};
    vmaGetHeapBudgets(Allocator, Budgets);

    OutStats.bHasMemoryBudgetExt = bGotExtBudget;
    for (uint32 i = 0; i < MemProps.memoryHeapCount; ++i)
    {
        const bool bDeviceLocal = (MemProps.memoryHeaps[i].flags & VK_MEMORY_HEAP_DEVICE_LOCAL_BIT) != 0;
        if (bDeviceLocal)
        {
            OutStats.DeviceLocalTotalBytes += MemProps.memoryHeaps[i].size;
            OutStats.VmaDeviceBlockBytes += Budgets[i].statistics.blockBytes;
            OutStats.VmaDeviceAllocBytes += Budgets[i].statistics.allocationBytes;
            if (bGotExtBudget)
            {
                OutStats.DeviceLocalUsageBytes += BudgetProps.heapUsage[i];
                OutStats.DeviceLocalBudgetBytes += BudgetProps.heapBudget[i];
            }
            else
            {
                OutStats.DeviceLocalUsageBytes += Budgets[i].usage;
                OutStats.DeviceLocalBudgetBytes += Budgets[i].budget;
            }
        }
        else
        {
            OutStats.VmaHostAllocBytes += Budgets[i].statistics.allocationBytes;
            if (bGotExtBudget)
            {
                OutStats.HostVisibleUsageBytes += BudgetProps.heapUsage[i];
                OutStats.HostVisibleBudgetBytes += BudgetProps.heapBudget[i];
            }
            else
            {
                OutStats.HostVisibleUsageBytes += Budgets[i].usage;
                OutStats.HostVisibleBudgetBytes += Budgets[i].budget;
            }
        }
    }

    OutStats.LiveTextureBytes = LiveTextureAllocBytes.load(std::memory_order_relaxed);
    OutStats.LiveBufferBytes = LiveBufferAllocBytes.load(std::memory_order_relaxed);
    OutStats.LiveAliasedHeapBytes = LiveAliasedHeapAllocBytes.load(std::memory_order_relaxed);
    OutStats.LiveASBytes = LiveASStorageBytes.load(std::memory_order_relaxed);
    return true;
}

bool FVulkanDynamicRHI::ReadbackTexture2D(const FRHITextureRef& Texture, TArray<uint8>& OutRGBA8, ERHIAccess CurrentAccess)
{
    if (!Texture) return false;
    auto VkTex = std::static_pointer_cast<FVulkanTexture>(Texture);
    if (VkTex->Image == VK_NULL_HANDLE) return false;

    const uint32 W = VkTex->Desc.Width;
    const uint32 H = VkTex->Desc.Height;
    const EPixelFormat Fmt = VkTex->Desc.Format;
    if (W == 0 || H == 0) return false;
    if (Fmt != EPixelFormat::R8G8B8A8_SRGB && Fmt != EPixelFormat::R8G8B8A8_UNORM && Fmt != EPixelFormat::B8G8R8A8_SRGB)
    {
        UNICORN_LOG(LogVulkanRHI, Error, "ReadbackTexture2D 不支持的像素格式: %d", static_cast<int>(Fmt));
        return false;
    }

    const uint64 ByteSize = static_cast<uint64>(W) * static_cast<uint64>(H) * 4ull;
    FRHIBufferDesc ReadbackDesc{ ByteSize, 0, EBufferUsageFlags::TransferDst | EBufferUsageFlags::CpuVisible, "TempTexReadback" };
    auto Staging = std::static_pointer_cast<FVulkanBuffer>(CreateBuffer(ReadbackDesc, nullptr));
    if (!Staging || !Staging->MappedPtr) return false;

    const VkImageLayout OldLayout = (CurrentAccess == ERHIAccess::Present)
        ? VK_IMAGE_LAYOUT_PRESENT_SRC_KHR
        : (CurrentAccess == ERHIAccess::RTV ? VK_IMAGE_LAYOUT_COLOR_ATTACHMENT_OPTIMAL : VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL);

    ImmediateSubmit([&](VkCommandBuffer Cmd) {
        VkImageMemoryBarrier2 ToSrc{};
        ToSrc.sType = VK_STRUCTURE_TYPE_IMAGE_MEMORY_BARRIER_2;
        ToSrc.srcStageMask = VK_PIPELINE_STAGE_2_COLOR_ATTACHMENT_OUTPUT_BIT | VK_PIPELINE_STAGE_2_COMPUTE_SHADER_BIT | VK_PIPELINE_STAGE_2_TRANSFER_BIT;
        ToSrc.srcAccessMask = VK_ACCESS_2_MEMORY_WRITE_BIT | VK_ACCESS_2_MEMORY_READ_BIT;
        ToSrc.dstStageMask = VK_PIPELINE_STAGE_2_TRANSFER_BIT;
        ToSrc.dstAccessMask = VK_ACCESS_2_TRANSFER_READ_BIT;
        ToSrc.oldLayout = OldLayout;
        ToSrc.newLayout = VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL;
        ToSrc.image = VkTex->Image;
        ToSrc.subresourceRange = { VK_IMAGE_ASPECT_COLOR_BIT, 0, 1, 0, 1 };

        VkDependencyInfo Dep{};
        Dep.sType = VK_STRUCTURE_TYPE_DEPENDENCY_INFO;
        Dep.imageMemoryBarrierCount = 1;
        Dep.pImageMemoryBarriers = &ToSrc;
        vkCmdPipelineBarrier2(Cmd, &Dep);

        VkBufferImageCopy Region{};
        Region.imageSubresource = { VK_IMAGE_ASPECT_COLOR_BIT, 0, 0, 1 };
        Region.imageExtent = { W, H, 1 };
        vkCmdCopyImageToBuffer(Cmd, VkTex->Image, VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL, Staging->Buffer, 1, &Region);

        VkImageMemoryBarrier2 Restore{};
        Restore.sType = VK_STRUCTURE_TYPE_IMAGE_MEMORY_BARRIER_2;
        Restore.srcStageMask = VK_PIPELINE_STAGE_2_TRANSFER_BIT;
        Restore.srcAccessMask = VK_ACCESS_2_TRANSFER_READ_BIT;
        Restore.dstStageMask = VK_PIPELINE_STAGE_2_FRAGMENT_SHADER_BIT | VK_PIPELINE_STAGE_2_COMPUTE_SHADER_BIT | VK_PIPELINE_STAGE_2_COLOR_ATTACHMENT_OUTPUT_BIT;
        Restore.dstAccessMask = VK_ACCESS_2_SHADER_SAMPLED_READ_BIT;
        Restore.oldLayout = VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL;
        Restore.newLayout = OldLayout;
        Restore.image = VkTex->Image;
        Restore.subresourceRange = { VK_IMAGE_ASPECT_COLOR_BIT, 0, 1, 0, 1 };

        Dep.pImageMemoryBarriers = &Restore;
        vkCmdPipelineBarrier2(Cmd, &Dep);
    });

    OutRGBA8.resize(static_cast<size_t>(ByteSize));
    std::memcpy(OutRGBA8.data(), Staging->MappedPtr, static_cast<size_t>(ByteSize));
    if (Fmt == EPixelFormat::B8G8R8A8_SRGB)
    {
        const size_t Pixels = static_cast<size_t>(W) * static_cast<size_t>(H);
        for (size_t i = 0; i < Pixels; ++i)
        {
            std::swap(OutRGBA8[i * 4 + 0], OutRGBA8[i * 4 + 2]);
        }
    }
    return true;
}

bool FVulkanDynamicRHI::ReadbackTexture2DFloat4(const FRHITextureRef& Texture, TArray<float>& OutRGBA32F, ERHIAccess CurrentAccess)
{
    if (!Texture) return false;
    auto VkTex = std::static_pointer_cast<FVulkanTexture>(Texture);
    if (VkTex->Image == VK_NULL_HANDLE) return false;

    const uint32 W = VkTex->Desc.Width;
    const uint32 H = VkTex->Desc.Height;
    if (W == 0 || H == 0 || VkTex->Desc.Format != EPixelFormat::R32G32B32A32_SFLOAT)
    {
        return false;
    }

    const uint64 ByteSize = static_cast<uint64>(W) * static_cast<uint64>(H) * 16ull;
    FRHIBufferDesc ReadbackDesc{ ByteSize, 0, EBufferUsageFlags::TransferDst | EBufferUsageFlags::CpuVisible, "TempTexReadbackF32" };
    auto Staging = std::static_pointer_cast<FVulkanBuffer>(CreateBuffer(ReadbackDesc, nullptr));
    if (!Staging || !Staging->MappedPtr) return false;

    const VkImageLayout OldLayout = (CurrentAccess == ERHIAccess::Present)
        ? VK_IMAGE_LAYOUT_PRESENT_SRC_KHR
        : (CurrentAccess == ERHIAccess::RTV ? VK_IMAGE_LAYOUT_COLOR_ATTACHMENT_OPTIMAL : VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL);

    ImmediateSubmit([&](VkCommandBuffer Cmd) {
        VkImageMemoryBarrier2 ToSrc{};
        ToSrc.sType = VK_STRUCTURE_TYPE_IMAGE_MEMORY_BARRIER_2;
        ToSrc.srcStageMask = VK_PIPELINE_STAGE_2_COLOR_ATTACHMENT_OUTPUT_BIT | VK_PIPELINE_STAGE_2_COMPUTE_SHADER_BIT | VK_PIPELINE_STAGE_2_TRANSFER_BIT;
        ToSrc.srcAccessMask = VK_ACCESS_2_MEMORY_WRITE_BIT | VK_ACCESS_2_MEMORY_READ_BIT;
        ToSrc.dstStageMask = VK_PIPELINE_STAGE_2_TRANSFER_BIT;
        ToSrc.dstAccessMask = VK_ACCESS_2_TRANSFER_READ_BIT;
        ToSrc.oldLayout = OldLayout;
        ToSrc.newLayout = VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL;
        ToSrc.image = VkTex->Image;
        ToSrc.subresourceRange = { VK_IMAGE_ASPECT_COLOR_BIT, 0, 1, 0, 1 };

        VkDependencyInfo Dep{};
        Dep.sType = VK_STRUCTURE_TYPE_DEPENDENCY_INFO;
        Dep.imageMemoryBarrierCount = 1;
        Dep.pImageMemoryBarriers = &ToSrc;
        vkCmdPipelineBarrier2(Cmd, &Dep);

        VkBufferImageCopy Region{};
        Region.imageSubresource = { VK_IMAGE_ASPECT_COLOR_BIT, 0, 0, 1 };
        Region.imageExtent = { W, H, 1 };
        vkCmdCopyImageToBuffer(Cmd, VkTex->Image, VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL, Staging->Buffer, 1, &Region);

        VkImageMemoryBarrier2 Restore{};
        Restore.sType = VK_STRUCTURE_TYPE_IMAGE_MEMORY_BARRIER_2;
        Restore.srcStageMask = VK_PIPELINE_STAGE_2_TRANSFER_BIT;
        Restore.srcAccessMask = VK_ACCESS_2_TRANSFER_READ_BIT;
        Restore.dstStageMask = VK_PIPELINE_STAGE_2_FRAGMENT_SHADER_BIT | VK_PIPELINE_STAGE_2_COMPUTE_SHADER_BIT | VK_PIPELINE_STAGE_2_COLOR_ATTACHMENT_OUTPUT_BIT;
        Restore.dstAccessMask = VK_ACCESS_2_SHADER_SAMPLED_READ_BIT;
        Restore.oldLayout = VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL;
        Restore.newLayout = OldLayout;
        Restore.image = VkTex->Image;
        Restore.subresourceRange = { VK_IMAGE_ASPECT_COLOR_BIT, 0, 1, 0, 1 };

        Dep.pImageMemoryBarriers = &Restore;
        vkCmdPipelineBarrier2(Cmd, &Dep);
    });

    OutRGBA32F.resize(static_cast<size_t>(W) * static_cast<size_t>(H) * 4ull);
    std::memcpy(OutRGBA32F.data(), Staging->MappedPtr, static_cast<size_t>(ByteSize));
    return true;
}

FRHISamplerRef FVulkanDynamicRHI::CreateSampler(const FRHISamplerDesc& Desc)
{
    VkSamplerCreateInfo Info{};
    Info.sType = VK_STRUCTURE_TYPE_SAMPLER_CREATE_INFO;
    const VkFilter F = (Desc.Filter == ESamplerFilter::Nearest) ? VK_FILTER_NEAREST : VK_FILTER_LINEAR;
    const VkSamplerAddressMode M = (Desc.AddressMode == ESamplerAddressMode::ClampToEdge)
        ? VK_SAMPLER_ADDRESS_MODE_CLAMP_TO_EDGE : VK_SAMPLER_ADDRESS_MODE_REPEAT;

    Info.magFilter = F;
    Info.minFilter = F;
    Info.mipmapMode = (Desc.Filter == ESamplerFilter::Nearest) ? VK_SAMPLER_MIPMAP_MODE_NEAREST : VK_SAMPLER_MIPMAP_MODE_LINEAR;
    Info.addressModeU = M;
    Info.addressModeV = M;
    Info.addressModeW = M;
    Info.anisotropyEnable = Desc.MaxAnisotropy > 1.0f ? VK_TRUE : VK_FALSE;
    Info.maxAnisotropy = std::clamp(Desc.MaxAnisotropy, 1.0f, 16.0f);
    Info.mipLodBias = std::clamp(Desc.MipLodBias, -14.0f, 14.0f);
    Info.maxLod = VK_LOD_CLAMP_NONE;

    auto Out = std::make_shared<FVulkanSampler>();
    Out->Device = Device;
    Out->DebugName = "Sampler";
    check(vkCreateSampler(Device, &Info, nullptr, &Out->Sampler) == VK_SUCCESS);

    Out->BindlessIndex = AllocateBindlessSamplerSlot();
    UpdateBindlessSampler(Out->BindlessIndex, Out->Sampler);
    return Out;
}

FRHIShaderRef FVulkanDynamicRHI::CreateShader(EShaderFrequency Frequency, TSpan<const uint8> SpirvBytes, FStringView EntryPoint, FStringView DebugName)
{
    VkShaderModuleCreateInfo Info{};
    Info.sType = VK_STRUCTURE_TYPE_SHADER_MODULE_CREATE_INFO;
    Info.codeSize = SpirvBytes.size();
    Info.pCode = reinterpret_cast<const uint32*>(SpirvBytes.data());

    auto Out = std::make_shared<FVulkanShader>();
    Out->Device = Device;
    Out->Frequency = Frequency;
    Out->EntryPoint = FString(EntryPoint);
    Out->DebugName = FString(DebugName);

    if (vkCreateShaderModule(Device, &Info, nullptr, &Out->Module) != VK_SUCCESS)
    {
        UNICORN_LOG(LogVulkanRHI, Error, "vkCreateShaderModule 失败: %s", Out->DebugName.c_str());
        return nullptr;
    }

    // M40-2 (SHADER-03): Reflect descriptor sets & push constant byte size via SPIRV-Cross
    // to build compact cached VkPipelineLayout instances instead of forcing 128B ALL-stage layouts.
    if (SpirvBytes.size() >= 4 && (SpirvBytes.size() % 4) == 0)
    {
        try
        {
            const uint32* Words = reinterpret_cast<const uint32*>(SpirvBytes.data());
            spirv_cross::CompilerReflection Reflect(Words, SpirvBytes.size() / 4);
            const auto Resources = Reflect.get_shader_resources();

            uint32 SetMask = 0u;
            auto AccumSets = [&](const auto& List) {
                for (const auto& Res : List)
                {
                    const uint32 SetIdx = Reflect.get_decoration(Res.id, spv::DecorationDescriptorSet);
                    if (SetIdx < 32u)
                    {
                        SetMask |= (1u << SetIdx);
                    }
                }
            };
            AccumSets(Resources.separate_images);
            AccumSets(Resources.separate_samplers);
            AccumSets(Resources.sampled_images);
            AccumSets(Resources.storage_images);
            AccumSets(Resources.storage_buffers);
            AccumSets(Resources.uniform_buffers);
            AccumSets(Resources.acceleration_structures);
            // Ensure Set 0 remains compatible with global Bindless descriptor binding
            Out->ReflectedDescriptorSetMask = SetMask | 1u;

            if (!Resources.push_constant_buffers.empty())
            {
                const auto& PC = Resources.push_constant_buffers[0];
                const auto& Type = Reflect.get_type(PC.base_type_id);
                const uint32 RawBytes = static_cast<uint32>(Reflect.get_declared_struct_size(Type));
                const uint32 AlignedBytes = (RawBytes + 3u) & ~3u;
                Out->ReflectedPushConstantBytes = std::min(AlignedBytes, GMaxPushConstantSize);
            }
        }
        catch (const std::exception& Ex)
        {
            UNICORN_LOG(LogVulkanRHI, Warning, "CreateShader SPIRV-Cross 反射失败 [%s]: %s，回退至保守布局",
                Out->DebugName.c_str(), Ex.what());
            Out->ReflectedDescriptorSetMask = Capabilities.bRayQuery ? 0x3u : 0x1u;
            Out->ReflectedPushConstantBytes = GMaxPushConstantSize;
        }
    }

    SetObjectDebugName(reinterpret_cast<uint64>(Out->Module), VK_OBJECT_TYPE_SHADER_MODULE, Out->DebugName);
    return Out;
}


void FVulkanDynamicRHI::DumpResourceSnapshotOnOOM(const char* ContextTag, uint64 FailedAllocBytes) const
{
    uint64 AllocB = 0, UsageB = 0;
    GetGpuMemoryHeapBudget(AllocB, UsageB);
    UNICORN_LOG(LogVulkanRHI, Error,
        "[UE5.9 OOM Resource Snapshot] Allocation '%s' (%llu bytes) failed! LiveTextures=%llu MB, LiveBuffers=%llu MB, AliasedHeaps=%llu MB, AS=%llu MB, HeapUsage=%llu/%llu MB",
        ContextTag ? ContextTag : "Unknown",
        static_cast<unsigned long long>(FailedAllocBytes),
        static_cast<unsigned long long>(LiveTextureAllocBytes.load() / (1024ull * 1024ull)),
        static_cast<unsigned long long>(LiveBufferAllocBytes.load() / (1024ull * 1024ull)),
        static_cast<unsigned long long>(LiveAliasedHeapAllocBytes.load() / (1024ull * 1024ull)),
        static_cast<unsigned long long>(LiveASStorageBytes.load() / (1024ull * 1024ull)),
        static_cast<unsigned long long>(UsageB / (1024ull * 1024ull)),
        static_cast<unsigned long long>(AllocB / (1024ull * 1024ull)));
}
