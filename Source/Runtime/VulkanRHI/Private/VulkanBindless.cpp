#include "VulkanInternal.h"

bool FVulkanDynamicRHI::CreateBindlessResources()
{
    const bool bEnableAS = Capabilities.bRayQuery;
    const uint32 BindingCount = bEnableAS ? 5u : 4u;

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

    Bindings[3].binding = 3;
    Bindings[3].descriptorType = VK_DESCRIPTOR_TYPE_STORAGE_BUFFER;
    Bindings[3].descriptorCount = GMaxBindlessStorageBuffers;
    Bindings[3].stageFlags = VK_SHADER_STAGE_ALL;

    Bindings[4].binding = 4;
    Bindings[4].descriptorType = VK_DESCRIPTOR_TYPE_ACCELERATION_STRUCTURE_KHR;
    Bindings[4].descriptorCount = GMaxFramesInFlight;
    Bindings[4].stageFlags = VK_SHADER_STAGE_COMPUTE_BIT | VK_SHADER_STAGE_FRAGMENT_BIT;

    const VkDescriptorBindingFlags CommonFlags =
        VK_DESCRIPTOR_BINDING_PARTIALLY_BOUND_BIT | VK_DESCRIPTOR_BINDING_UPDATE_AFTER_BIND_BIT;
    const VkDescriptorBindingFlags ASFlags =
        VK_DESCRIPTOR_BINDING_PARTIALLY_BOUND_BIT | (bASUpdateAfterBind ? VK_DESCRIPTOR_BINDING_UPDATE_AFTER_BIND_BIT : 0u);
    VkDescriptorBindingFlags Flags[5] = { CommonFlags, CommonFlags, CommonFlags, CommonFlags, ASFlags };

    VkDescriptorSetLayoutBindingFlagsCreateInfo FlagsInfo{};
    FlagsInfo.sType = VK_STRUCTURE_TYPE_DESCRIPTOR_SET_LAYOUT_BINDING_FLAGS_CREATE_INFO;
    FlagsInfo.bindingCount = BindingCount;
    FlagsInfo.pBindingFlags = Flags;

    VkDescriptorSetLayoutCreateInfo LayoutInfo{};
    LayoutInfo.sType = VK_STRUCTURE_TYPE_DESCRIPTOR_SET_LAYOUT_CREATE_INFO;
    LayoutInfo.pNext = &FlagsInfo;
    LayoutInfo.flags = VK_DESCRIPTOR_SET_LAYOUT_CREATE_UPDATE_AFTER_BIND_POOL_BIT;
    LayoutInfo.bindingCount = BindingCount;
    LayoutInfo.pBindings = Bindings;
    if (vkCreateDescriptorSetLayout(Device, &LayoutInfo, nullptr, &BindlessSetLayout) != VK_SUCCESS)
    {
        return false;
    }

    VkDescriptorPoolSize PoolSizes[5] = {
        { VK_DESCRIPTOR_TYPE_SAMPLED_IMAGE,              GMaxBindlessTextures },
        { VK_DESCRIPTOR_TYPE_SAMPLER,                    GMaxBindlessSamplers },
        { VK_DESCRIPTOR_TYPE_STORAGE_IMAGE,              GMaxBindlessStorageImages },
        { VK_DESCRIPTOR_TYPE_STORAGE_BUFFER,             GMaxBindlessStorageBuffers },
        { VK_DESCRIPTOR_TYPE_ACCELERATION_STRUCTURE_KHR, GMaxFramesInFlight }
    };

    VkDescriptorPoolCreateInfo PoolInfo{};
    PoolInfo.sType = VK_STRUCTURE_TYPE_DESCRIPTOR_POOL_CREATE_INFO;
    PoolInfo.flags = VK_DESCRIPTOR_POOL_CREATE_UPDATE_AFTER_BIND_BIT;
    PoolInfo.maxSets = 1;
    PoolInfo.poolSizeCount = BindingCount;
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

    VkPushConstantRange PushRange{};
    PushRange.stageFlags = VK_SHADER_STAGE_ALL;
    PushRange.offset = 0;
    PushRange.size = GMaxPushConstantSize;

    VkPipelineLayoutCreateInfo PLInfo{};
    PLInfo.sType = VK_STRUCTURE_TYPE_PIPELINE_LAYOUT_CREATE_INFO;
    PLInfo.setLayoutCount = 1;
    PLInfo.pSetLayouts = &BindlessSetLayout;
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

    VkWriteDescriptorSet Write{};
    Write.sType = VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET;
    Write.dstSet = BindlessDescriptorSet;
    Write.dstBinding = 3;
    Write.dstArrayElement = Slot;
    Write.descriptorCount = 1;
    Write.descriptorType = VK_DESCRIPTOR_TYPE_STORAGE_BUFFER;
    Write.pBufferInfo = &BufInfo;
    vkUpdateDescriptorSets(Device, 1, &Write, 0, nullptr);
}
