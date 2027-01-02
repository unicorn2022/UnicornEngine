#include "VulkanInternal.h"

bool FVulkanDynamicRHI::CreateBindlessResources()
{
    const bool bEnableAS = Capabilities.bRayQuery;

    VkDescriptorSetLayoutBinding Bindings[5]{};
    Bindings[0].binding = 0;
    Bindings[0].descriptorType = VK_DESCRIPTOR_TYPE_SAMPLED_IMAGE;
    Bindings[0].descriptorCount = GMaxBindlessTextures;
    Bindings[0].stageFlags = VK_SHADER_STAGE_ALL;

    Bindings[1].binding = 1;
    Bindings[1].descriptorType = VK_DESCRIPTOR_TYPE_SAMPLER;
    Bindings[1].descriptorCount = GMaxBindlessSamplers;
    Bindings[1].stageFlags = VK_SHADER_STAGE_ALL;

    Bindings[2].binding = 2;
    Bindings[2].descriptorType = VK_DESCRIPTOR_TYPE_STORAGE_IMAGE;
    Bindings[2].descriptorCount = GMaxBindlessStorageImages;
    Bindings[2].stageFlags = VK_SHADER_STAGE_ALL;

    // Binding 3: Read-only ByteAddressBuffer[] (SPIR-V NonWritable -> scalar/constant cache)
    Bindings[3].binding = 3;
    Bindings[3].descriptorType = VK_DESCRIPTOR_TYPE_STORAGE_BUFFER;
    Bindings[3].descriptorCount = GMaxBindlessStorageBuffers;
    Bindings[3].stageFlags = VK_SHADER_STAGE_ALL;

    // Binding 4: Read-write RWByteAddressBuffer[] (Compute UAV writes)
    Bindings[4].binding = 4;
    Bindings[4].descriptorType = VK_DESCRIPTOR_TYPE_STORAGE_BUFFER;
    Bindings[4].descriptorCount = GMaxBindlessStorageBuffers;
    Bindings[4].stageFlags = VK_SHADER_STAGE_ALL;

    const VkDescriptorBindingFlags CommonFlags =
        VK_DESCRIPTOR_BINDING_PARTIALLY_BOUND_BIT | VK_DESCRIPTOR_BINDING_UPDATE_AFTER_BIND_BIT;
    VkDescriptorBindingFlags Flags[5] = { CommonFlags, CommonFlags, CommonFlags, CommonFlags, CommonFlags };

    VkDescriptorSetLayoutBindingFlagsCreateInfo FlagsInfo{};
    FlagsInfo.sType = VK_STRUCTURE_TYPE_DESCRIPTOR_SET_LAYOUT_BINDING_FLAGS_CREATE_INFO;
    FlagsInfo.bindingCount = 5u;
    FlagsInfo.pBindingFlags = Flags;

    VkDescriptorSetLayoutCreateInfo LayoutInfo{};
    LayoutInfo.sType = VK_STRUCTURE_TYPE_DESCRIPTOR_SET_LAYOUT_CREATE_INFO;
    LayoutInfo.pNext = &FlagsInfo;
    LayoutInfo.flags = VK_DESCRIPTOR_SET_LAYOUT_CREATE_UPDATE_AFTER_BIND_POOL_BIT;
    LayoutInfo.bindingCount = 5u;
    LayoutInfo.pBindings = Bindings;
    if (vkCreateDescriptorSetLayout(Device, &LayoutInfo, nullptr, &BindlessSetLayout) != VK_SUCCESS)
    {
        return false;
    }

    VkDescriptorPoolSize PoolSizes[4] = {
        { VK_DESCRIPTOR_TYPE_SAMPLED_IMAGE,  GMaxBindlessTextures },
        { VK_DESCRIPTOR_TYPE_SAMPLER,        GMaxBindlessSamplers },
        { VK_DESCRIPTOR_TYPE_STORAGE_IMAGE,  GMaxBindlessStorageImages },
        { VK_DESCRIPTOR_TYPE_STORAGE_BUFFER, GMaxBindlessStorageBuffers * 2u }
    };

    VkDescriptorPoolCreateInfo PoolInfo{};
    PoolInfo.sType = VK_STRUCTURE_TYPE_DESCRIPTOR_POOL_CREATE_INFO;
    PoolInfo.flags = VK_DESCRIPTOR_POOL_CREATE_UPDATE_AFTER_BIND_BIT;
    PoolInfo.maxSets = 1;
    PoolInfo.poolSizeCount = 4u;
    PoolInfo.pPoolSizes = PoolSizes;
    if (vkCreateDescriptorPool(Device, &PoolInfo, nullptr, &BindlessDescriptorPool) != VK_SUCCESS)
    {
        return false;
    }

    VkDescriptorSetAllocateInfo AllocInfo{};
    AllocInfo.sType = VK_STRUCTURE_TYPE_DESCRIPTOR_SET_ALLOCATE_INFO;
    AllocInfo.descriptorPool = BindlessDescriptorPool;
    AllocInfo.descriptorSetCount = 1;
    AllocInfo.pSetLayouts = &BindlessSetLayout;
    if (vkAllocateDescriptorSets(Device, &AllocInfo, &BindlessDescriptorSet) != VK_SUCCESS)
    {
        return false;
    }

    VkDescriptorSetLayout SetLayouts[2] = { BindlessSetLayout, VK_NULL_HANDLE };
    uint32 SetLayoutCount = 1u;
    if (bEnableAS)
    {
        VkDescriptorSetLayoutBinding ASBinding{};
        ASBinding.binding = 0;
        ASBinding.descriptorType = VK_DESCRIPTOR_TYPE_ACCELERATION_STRUCTURE_KHR;
        ASBinding.descriptorCount = GMaxFramesInFlight;
        ASBinding.stageFlags = VK_SHADER_STAGE_COMPUTE_BIT | VK_SHADER_STAGE_FRAGMENT_BIT;

        const VkDescriptorBindingFlags ASFlags =
            VK_DESCRIPTOR_BINDING_PARTIALLY_BOUND_BIT |
            (bASUpdateAfterBind ? VK_DESCRIPTOR_BINDING_UPDATE_AFTER_BIND_BIT : 0u);
        VkDescriptorSetLayoutBindingFlagsCreateInfo ASFlagsInfo{};
        ASFlagsInfo.sType = VK_STRUCTURE_TYPE_DESCRIPTOR_SET_LAYOUT_BINDING_FLAGS_CREATE_INFO;
        ASFlagsInfo.bindingCount = 1u;
        ASFlagsInfo.pBindingFlags = &ASFlags;

        VkDescriptorSetLayoutCreateInfo ASLayoutInfo{};
        ASLayoutInfo.sType = VK_STRUCTURE_TYPE_DESCRIPTOR_SET_LAYOUT_CREATE_INFO;
        ASLayoutInfo.pNext = &ASFlagsInfo;
        ASLayoutInfo.flags = bASUpdateAfterBind ? VK_DESCRIPTOR_SET_LAYOUT_CREATE_UPDATE_AFTER_BIND_POOL_BIT : 0u;
        ASLayoutInfo.bindingCount = 1u;
        ASLayoutInfo.pBindings = &ASBinding;
        if (vkCreateDescriptorSetLayout(Device, &ASLayoutInfo, nullptr, &ASSetLayout) != VK_SUCCESS)
        {
            return false;
        }

        VkDescriptorPoolSize ASPoolSize{ VK_DESCRIPTOR_TYPE_ACCELERATION_STRUCTURE_KHR, GMaxFramesInFlight * GMaxFramesInFlight * 4u };
        VkDescriptorPoolCreateInfo ASPoolInfo{};
        ASPoolInfo.sType = VK_STRUCTURE_TYPE_DESCRIPTOR_POOL_CREATE_INFO;
        ASPoolInfo.flags = bASUpdateAfterBind
            ? VK_DESCRIPTOR_POOL_CREATE_UPDATE_AFTER_BIND_BIT
            : VK_DESCRIPTOR_POOL_CREATE_FREE_DESCRIPTOR_SET_BIT;
        ASPoolInfo.maxSets = GMaxFramesInFlight * 4u;
        ASPoolInfo.poolSizeCount = 1u;
        ASPoolInfo.pPoolSizes = &ASPoolSize;
        if (vkCreateDescriptorPool(Device, &ASPoolInfo, nullptr, &ASDescriptorPool) != VK_SUCCESS)
        {
            return false;
        }

        VkDescriptorSetLayout ASLayouts[GMaxFramesInFlight];
        for (uint32 i = 0; i < GMaxFramesInFlight; ++i)
        {
            ASLayouts[i] = ASSetLayout;
        }
        VkDescriptorSetAllocateInfo ASAllocInfo{};
        ASAllocInfo.sType = VK_STRUCTURE_TYPE_DESCRIPTOR_SET_ALLOCATE_INFO;
        ASAllocInfo.descriptorPool = ASDescriptorPool;
        ASAllocInfo.descriptorSetCount = GMaxFramesInFlight;
        ASAllocInfo.pSetLayouts = ASLayouts;
        if (vkAllocateDescriptorSets(Device, &ASAllocInfo, PerFrameASDescriptorSets) != VK_SUCCESS)
        {
            return false;
        }

        SetLayouts[1] = ASSetLayout;
        SetLayoutCount = 2u;
    }

    VkPushConstantRange PushRange{};
    PushRange.stageFlags = VK_SHADER_STAGE_ALL;
    PushRange.offset = 0;
    PushRange.size = GMaxPushConstantSize;

    VkPipelineLayoutCreateInfo PLInfo{};
    PLInfo.sType = VK_STRUCTURE_TYPE_PIPELINE_LAYOUT_CREATE_INFO;
    PLInfo.setLayoutCount = SetLayoutCount;
    PLInfo.pSetLayouts = SetLayouts;
    PLInfo.pushConstantRangeCount = 1;
    PLInfo.pPushConstantRanges = &PushRange;
    return vkCreatePipelineLayout(Device, &PLInfo, nullptr, &SharedPipelineLayout) == VK_SUCCESS;
}

uint32 FVulkanDynamicRHI::AllocateBindlessTextureSlot()
{
    std::lock_guard Lock(BindlessSlotMutex);
    if (!FreeBindlessTextureSlots.empty())
    {
        const uint32 Slot = FreeBindlessTextureSlots.back();
        FreeBindlessTextureSlots.pop_back();
        return Slot;
    }
    const uint32 Slot = NextBindlessTextureSlot.fetch_add(1, std::memory_order_relaxed);
    checkf(Slot < GMaxBindlessTextures, "Bindless texture heap exhausted!");
    return Slot;
}

uint32 FVulkanDynamicRHI::AllocateBindlessSamplerSlot()
{
    std::lock_guard Lock(BindlessSlotMutex);
    if (!FreeBindlessSamplerSlots.empty())
    {
        const uint32 Slot = FreeBindlessSamplerSlots.back();
        FreeBindlessSamplerSlots.pop_back();
        return Slot;
    }
    const uint32 Slot = NextBindlessSamplerSlot.fetch_add(1, std::memory_order_relaxed);
    checkf(Slot < GMaxBindlessSamplers, "Bindless sampler heap exhausted!");
    return Slot;
}

uint32 FVulkanDynamicRHI::AllocateBindlessStorageImageSlot()
{
    std::lock_guard Lock(BindlessSlotMutex);
    if (!FreeBindlessStorageImageSlots.empty())
    {
        const uint32 Slot = FreeBindlessStorageImageSlots.back();
        FreeBindlessStorageImageSlots.pop_back();
        return Slot;
    }
    const uint32 Slot = NextBindlessStorageImageSlot.fetch_add(1, std::memory_order_relaxed);
    checkf(Slot < GMaxBindlessStorageImages, "Bindless storage image heap exhausted!");
    return Slot;
}

uint32 FVulkanDynamicRHI::AllocateBindlessStorageBufferSlot()
{
    std::lock_guard Lock(BindlessSlotMutex);
    if (!FreeBindlessStorageBufferSlots.empty())
    {
        const uint32 Slot = FreeBindlessStorageBufferSlots.back();
        FreeBindlessStorageBufferSlots.pop_back();
        return Slot;
    }
    const uint32 Slot = NextBindlessStorageBufferSlot.fetch_add(1, std::memory_order_relaxed);
    checkf(Slot < GMaxBindlessStorageBuffers, "Bindless storage buffer heap exhausted!");
    return Slot;
}

void FVulkanDynamicRHI::FreeBindlessTextureSlot(uint32 Slot)
{
    if (Slot == UINT32_MAX) return;
    std::lock_guard Lock(BindlessSlotMutex);
    FreeBindlessTextureSlots.push_back(Slot);
}

void FVulkanDynamicRHI::FreeBindlessSamplerSlot(uint32 Slot)
{
    if (Slot == UINT32_MAX) return;
    std::lock_guard Lock(BindlessSlotMutex);
    FreeBindlessSamplerSlots.push_back(Slot);
}

void FVulkanDynamicRHI::FreeBindlessStorageImageSlot(uint32 Slot)
{
    if (Slot == UINT32_MAX) return;
    std::lock_guard Lock(BindlessSlotMutex);
    FreeBindlessStorageImageSlots.push_back(Slot);
}

void FVulkanDynamicRHI::FreeBindlessStorageBufferSlot(uint32 Slot)
{
    if (Slot == UINT32_MAX) return;
    std::lock_guard Lock(BindlessSlotMutex);
    FreeBindlessStorageBufferSlots.push_back(Slot);
}

void FVulkanDynamicRHI::UpdateBindlessTexture(uint32 Slot, VkImageView View, bool bIsDepth)
{
    std::lock_guard Lock(BindlessDescriptorMutex);
    VkDescriptorImageInfo ImgInfo{};
    ImgInfo.imageView = View;
    ImgInfo.imageLayout = bIsDepth ? VK_IMAGE_LAYOUT_DEPTH_STENCIL_READ_ONLY_OPTIMAL : VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL;

    VkWriteDescriptorSet Write{};
    Write.sType = VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET;
    Write.dstSet = BindlessDescriptorSet;
    Write.dstBinding = 0;
    Write.dstArrayElement = Slot;
    Write.descriptorCount = 1;
    Write.descriptorType = VK_DESCRIPTOR_TYPE_SAMPLED_IMAGE;
    Write.pImageInfo = &ImgInfo;
    vkUpdateDescriptorSets(Device, 1, &Write, 0, nullptr);
}

void FVulkanDynamicRHI::UpdateBindlessSampler(uint32 Slot, VkSampler Sampler)
{
    std::lock_guard Lock(BindlessDescriptorMutex);
    VkDescriptorImageInfo ImgInfo{};
    ImgInfo.sampler = Sampler;

    VkWriteDescriptorSet Write{};
    Write.sType = VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET;
    Write.dstSet = BindlessDescriptorSet;
    Write.dstBinding = 1;
    Write.dstArrayElement = Slot;
    Write.descriptorCount = 1;
    Write.descriptorType = VK_DESCRIPTOR_TYPE_SAMPLER;
    Write.pImageInfo = &ImgInfo;
    vkUpdateDescriptorSets(Device, 1, &Write, 0, nullptr);
}

void FVulkanDynamicRHI::UpdateBindlessStorageImage(uint32 Slot, VkImageView View)
{
    std::lock_guard Lock(BindlessDescriptorMutex);
    VkDescriptorImageInfo ImgInfo{};
    ImgInfo.imageView = View;
    ImgInfo.imageLayout = VK_IMAGE_LAYOUT_GENERAL;

    VkWriteDescriptorSet Write{};
    Write.sType = VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET;
    Write.dstSet = BindlessDescriptorSet;
    Write.dstBinding = 2;
    Write.dstArrayElement = Slot;
    Write.descriptorCount = 1;
    Write.descriptorType = VK_DESCRIPTOR_TYPE_STORAGE_IMAGE;
    Write.pImageInfo = &ImgInfo;
    vkUpdateDescriptorSets(Device, 1, &Write, 0, nullptr);
}

void FVulkanDynamicRHI::UpdateBindlessStorageBuffer(uint32 Slot, VkBuffer Buffer, uint64 Range)
{
    std::lock_guard Lock(BindlessDescriptorMutex);
    VkDescriptorBufferInfo BufInfo{};
    BufInfo.buffer = Buffer;
    BufInfo.offset = 0;
    BufInfo.range = Range;

    VkWriteDescriptorSet Writes[2]{};
    Writes[0].sType = VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET;
    Writes[0].dstSet = BindlessDescriptorSet;
    Writes[0].dstBinding = 3;
    Writes[0].dstArrayElement = Slot;
    Writes[0].descriptorCount = 1;
    Writes[0].descriptorType = VK_DESCRIPTOR_TYPE_STORAGE_BUFFER;
    Writes[0].pBufferInfo = &BufInfo;

    Writes[1].sType = VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET;
    Writes[1].dstSet = BindlessDescriptorSet;
    Writes[1].dstBinding = 4;
    Writes[1].dstArrayElement = Slot;
    Writes[1].descriptorCount = 1;
    Writes[1].descriptorType = VK_DESCRIPTOR_TYPE_STORAGE_BUFFER;
    Writes[1].pBufferInfo = &BufInfo;
    vkUpdateDescriptorSets(Device, 2, Writes, 0, nullptr);
}

void FVulkanDynamicRHI::UpdateBindlessStorageBufferUsage(uint32 Slot, VkBuffer Buffer, uint64 Range, EBufferUsageFlags Usage)
{
    std::lock_guard Lock(BindlessDescriptorMutex);
    VkDescriptorBufferInfo BufInfo{ Buffer, 0, Range };
    VkWriteDescriptorSet Writes[2]{};
    uint32 Count = 0;

    Writes[Count].sType = VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET;
    Writes[Count].dstSet = BindlessDescriptorSet;
    Writes[Count].dstBinding = 3; // RO ByteAddressBuffer
    Writes[Count].dstArrayElement = Slot;
    Writes[Count].descriptorCount = 1;
    Writes[Count].descriptorType = VK_DESCRIPTOR_TYPE_STORAGE_BUFFER;
    Writes[Count].pBufferInfo = &BufInfo;
    ++Count;

    if (EnumHasAnyFlags(Usage, EBufferUsageFlags::StorageBuffer))
    {
        Writes[Count].sType = VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET;
        Writes[Count].dstSet = BindlessDescriptorSet;
        Writes[Count].dstBinding = 4; // RW RWByteAddressBuffer
        Writes[Count].dstArrayElement = Slot;
        Writes[Count].descriptorCount = 1;
        Writes[Count].descriptorType = VK_DESCRIPTOR_TYPE_STORAGE_BUFFER;
        Writes[Count].pBufferInfo = &BufInfo;
        ++Count;
    }
    vkUpdateDescriptorSets(Device, Count, Writes, 0, nullptr);
}
