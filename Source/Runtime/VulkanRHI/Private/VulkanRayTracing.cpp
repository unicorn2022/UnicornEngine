#include "VulkanInternal.h"

namespace
{
    uint64 AlignUpU64(uint64 Value, uint64 Alignment)
    {
        if (Alignment <= 1) return Value;
        return (Value + Alignment - 1) & ~(Alignment - 1);
    }

    VkTransformMatrixKHR ToVkTransformMatrix(const FMatrix& M)
    {
        // FMatrix is column-major (M[col][row]); VkTransformMatrixKHR is 3x4 row-major
        VkTransformMatrixKHR Out{};
        for (int r = 0; r < 3; ++r)
        {
            for (int c = 0; c < 4; ++c)
            {
                Out.matrix[r][c] = M.M[c][r];
            }
        }
        return Out;
    }
}

FVulkanAccelerationStructure::~FVulkanAccelerationStructure()
{
    if (GDynamicRHI && Handle != VK_NULL_HANDLE)
    {
        auto* VkRHI = static_cast<FVulkanDynamicRHI*>(GDynamicRHI);
        VkDevice Dev = Device;
        VkAccelerationStructureKHR AS = Handle;
        FRHIBufferRef KeepStorage = std::move(StorageBuffer);
        VkRHI->EnqueueDeferredDeletion([Dev, AS, KeepStorage]() mutable {
            if (Dev != VK_NULL_HANDLE && AS != VK_NULL_HANDLE && vkDestroyAccelerationStructureKHR)
            {
                vkDestroyAccelerationStructureKHR(Dev, AS, nullptr);
            }
            KeepStorage.reset();
        });
    }
}

FRHIAccelerationStructureRef FVulkanDynamicRHI::BuildBottomLevelAS(const FRHIBLASGeometryDesc& Geom, FStringView DebugName)
{
    if (!Capabilities.bRayQuery || !Geom.VertexBuffer || !Geom.IndexBuffer || Geom.TriangleCount == 0 || Geom.VertexCount == 0)
    {
        return nullptr;
    }
    if (!vkGetAccelerationStructureBuildSizesKHR || !vkCreateAccelerationStructureKHR ||
        !vkCmdBuildAccelerationStructuresKHR || !vkGetAccelerationStructureDeviceAddressKHR)
    {
        return nullptr;
    }

    const uint64 VBAddr = Geom.VertexBuffer->GetDeviceAddress() + Geom.VertexOffsetBytes;
    const uint64 IBAddr = Geom.IndexBuffer->GetDeviceAddress() + Geom.IndexOffsetBytes;
    if (VBAddr == 0 || IBAddr == 0)
    {
        return nullptr;
    }

    VkAccelerationStructureGeometryTrianglesDataKHR Tris{};
    Tris.sType = VK_STRUCTURE_TYPE_ACCELERATION_STRUCTURE_GEOMETRY_TRIANGLES_DATA_KHR;
    Tris.vertexFormat = VK_FORMAT_R32G32B32_SFLOAT;
    Tris.vertexData.deviceAddress = VBAddr;
    Tris.vertexStride = Geom.VertexStride;
    Tris.maxVertex = Geom.VertexCount - 1u;
    Tris.indexType = VK_INDEX_TYPE_UINT32;
    Tris.indexData.deviceAddress = IBAddr;

    VkAccelerationStructureGeometryKHR AsGeom{};
    AsGeom.sType = VK_STRUCTURE_TYPE_ACCELERATION_STRUCTURE_GEOMETRY_KHR;
    AsGeom.geometryType = VK_GEOMETRY_TYPE_TRIANGLES_KHR;
    AsGeom.flags = Geom.bOpaque ? VK_GEOMETRY_OPAQUE_BIT_KHR : 0u;
    AsGeom.geometry.triangles = Tris;

    VkAccelerationStructureBuildGeometryInfoKHR BuildInfo{};
    BuildInfo.sType = VK_STRUCTURE_TYPE_ACCELERATION_STRUCTURE_BUILD_GEOMETRY_INFO_KHR;
    BuildInfo.type = VK_ACCELERATION_STRUCTURE_TYPE_BOTTOM_LEVEL_KHR;
    BuildInfo.flags = Geom.bPreferFastBuild
        ? VK_BUILD_ACCELERATION_STRUCTURE_PREFER_FAST_BUILD_BIT_KHR
        : VK_BUILD_ACCELERATION_STRUCTURE_PREFER_FAST_TRACE_BIT_KHR;
    BuildInfo.mode = VK_BUILD_ACCELERATION_STRUCTURE_MODE_BUILD_KHR;
    BuildInfo.geometryCount = 1;
    BuildInfo.pGeometries = &AsGeom;

    VkAccelerationStructureBuildSizesInfoKHR Sizes{};
    Sizes.sType = VK_STRUCTURE_TYPE_ACCELERATION_STRUCTURE_BUILD_SIZES_INFO_KHR;
    vkGetAccelerationStructureBuildSizesKHR(
        Device, VK_ACCELERATION_STRUCTURE_BUILD_TYPE_DEVICE_KHR,
        &BuildInfo, &Geom.TriangleCount, &Sizes);

    const FString NameStr(DebugName);
    FRHIBufferRef Storage = CreateBuffer({
        Sizes.accelerationStructureSize, 0,
        EBufferUsageFlags::AccelerationStructureStorage,
        NameStr + "_Storage"
    });
    if (!Storage) return nullptr;

    VkAccelerationStructureCreateInfoKHR CreateInfo{};
    CreateInfo.sType = VK_STRUCTURE_TYPE_ACCELERATION_STRUCTURE_CREATE_INFO_KHR;
    CreateInfo.buffer = std::static_pointer_cast<FVulkanBuffer>(Storage)->Buffer;
    CreateInfo.offset = 0;
    CreateInfo.size = Sizes.accelerationStructureSize;
    CreateInfo.type = VK_ACCELERATION_STRUCTURE_TYPE_BOTTOM_LEVEL_KHR;

    VkAccelerationStructureKHR Handle = VK_NULL_HANDLE;
    if (vkCreateAccelerationStructureKHR(Device, &CreateInfo, nullptr, &Handle) != VK_SUCCESS)
    {
        return nullptr;
    }
    SetObjectDebugName(reinterpret_cast<uint64>(Handle), VK_OBJECT_TYPE_ACCELERATION_STRUCTURE_KHR, NameStr);

    const uint64 ScratchAllocSize = Sizes.buildScratchSize + MinASScratchAlignment;
    FRHIBufferRef Scratch = CreateBuffer({
        ScratchAllocSize, 0,
        EBufferUsageFlags::StorageBuffer | EBufferUsageFlags::ShaderDeviceAddress,
        NameStr + "_Scratch"
    });
    const uint64 AlignedScratchAddr = AlignUpU64(Scratch->GetDeviceAddress(), MinASScratchAlignment);

    VkAccelerationStructureDeviceAddressInfoKHR AddrInfo{};
    AddrInfo.sType = VK_STRUCTURE_TYPE_ACCELERATION_STRUCTURE_DEVICE_ADDRESS_INFO_KHR;
    AddrInfo.accelerationStructure = Handle;

    auto Out = std::make_shared<FVulkanAccelerationStructure>();
    Out->Handle = Handle;
    Out->StorageBuffer = std::move(Storage);
    Out->DeviceAddress = vkGetAccelerationStructureDeviceAddressKHR(Device, &AddrInfo);
    Out->Device = Device;
    Out->DebugName = NameStr;

    FPendingASBuild Pending;
    Pending.bIsTLAS = false;
    Pending.DstHandle = Handle;
    Pending.Geom = AsGeom;
    Pending.BuildInfo = BuildInfo;
    Pending.BuildInfo.dstAccelerationStructure = Handle;
    Pending.BuildInfo.scratchData.deviceAddress = AlignedScratchAddr;
    Pending.BuildInfo.pGeometries = nullptr; // Fixed up at record time
    Pending.PrimitiveCount = Geom.TriangleCount;
    Pending.KeepAliveBuffers = { Scratch, Geom.VertexBuffer, Geom.IndexBuffer };
    Pending.KeepAliveAS = Out;
    {
        std::lock_guard Lock(PendingASMutex);
        PendingASBuilds.push_back(std::move(Pending));
    }
    return Out;
}

FRHIAccelerationStructureRef FVulkanDynamicRHI::BuildTopLevelAS(TSpan<const FRHITLASInstanceDesc> Instances, FStringView DebugName)
{
    if (!Capabilities.bRayQuery || Instances.empty())
    {
        return nullptr;
    }
    if (!vkGetAccelerationStructureBuildSizesKHR || !vkCreateAccelerationStructureKHR ||
        !vkCmdBuildAccelerationStructuresKHR || !vkGetAccelerationStructureDeviceAddressKHR)
    {
        return nullptr;
    }

    TArray<VkAccelerationStructureInstanceKHR> VkInsts(Instances.size());
    for (size_t i = 0; i < Instances.size(); ++i)
    {
        auto& Dst = VkInsts[i];
        std::memset(&Dst, 0, sizeof(Dst));
        Dst.transform = ToVkTransformMatrix(Instances[i].WorldMatrix);
        Dst.instanceCustomIndex = Instances[i].CustomInstanceId & 0x00FFFFFFu;
        Dst.mask = Instances[i].Mask & 0xFFu;
        Dst.instanceShaderBindingTableRecordOffset = 0;
        Dst.flags = VK_GEOMETRY_INSTANCE_TRIANGLE_FACING_CULL_DISABLE_BIT_KHR;
        Dst.accelerationStructureReference = Instances[i].BlasDeviceAddress;
    }

    const FString NameStr(DebugName);
    const uint64 InstBytes = static_cast<uint64>(VkInsts.size() * sizeof(VkAccelerationStructureInstanceKHR));
    FRHIBufferRef InstBuf = CreateBuffer({
        InstBytes, sizeof(VkAccelerationStructureInstanceKHR),
        EBufferUsageFlags::AccelerationStructureInput | EBufferUsageFlags::ShaderDeviceAddress | EBufferUsageFlags::CpuVisible,
        NameStr + "_Instances"
    }, VkInsts.data());

    VkAccelerationStructureGeometryInstancesDataKHR InstData{};
    InstData.sType = VK_STRUCTURE_TYPE_ACCELERATION_STRUCTURE_GEOMETRY_INSTANCES_DATA_KHR;
    InstData.arrayOfPointers = VK_FALSE;
    InstData.data.deviceAddress = InstBuf->GetDeviceAddress();

    VkAccelerationStructureGeometryKHR AsGeom{};
    AsGeom.sType = VK_STRUCTURE_TYPE_ACCELERATION_STRUCTURE_GEOMETRY_KHR;
    AsGeom.geometryType = VK_GEOMETRY_TYPE_INSTANCES_KHR;
    AsGeom.geometry.instances = InstData;

    VkAccelerationStructureBuildGeometryInfoKHR BuildInfo{};
    BuildInfo.sType = VK_STRUCTURE_TYPE_ACCELERATION_STRUCTURE_BUILD_GEOMETRY_INFO_KHR;
    BuildInfo.type = VK_ACCELERATION_STRUCTURE_TYPE_TOP_LEVEL_KHR;
    BuildInfo.flags = VK_BUILD_ACCELERATION_STRUCTURE_PREFER_FAST_BUILD_BIT_KHR;
    BuildInfo.mode = VK_BUILD_ACCELERATION_STRUCTURE_MODE_BUILD_KHR;
    BuildInfo.geometryCount = 1;
    BuildInfo.pGeometries = &AsGeom;

    const uint32 PrimCount = static_cast<uint32>(Instances.size());
    VkAccelerationStructureBuildSizesInfoKHR Sizes{};
    Sizes.sType = VK_STRUCTURE_TYPE_ACCELERATION_STRUCTURE_BUILD_SIZES_INFO_KHR;
    vkGetAccelerationStructureBuildSizesKHR(
        Device, VK_ACCELERATION_STRUCTURE_BUILD_TYPE_DEVICE_KHR,
        &BuildInfo, &PrimCount, &Sizes);

    FRHIBufferRef Storage = CreateBuffer({
        Sizes.accelerationStructureSize, 0,
        EBufferUsageFlags::AccelerationStructureStorage,
        NameStr + "_Storage"
    });
    if (!Storage) return nullptr;

    VkAccelerationStructureCreateInfoKHR CreateInfo{};
    CreateInfo.sType = VK_STRUCTURE_TYPE_ACCELERATION_STRUCTURE_CREATE_INFO_KHR;
    CreateInfo.buffer = std::static_pointer_cast<FVulkanBuffer>(Storage)->Buffer;
    CreateInfo.offset = 0;
    CreateInfo.size = Sizes.accelerationStructureSize;
    CreateInfo.type = VK_ACCELERATION_STRUCTURE_TYPE_TOP_LEVEL_KHR;

    VkAccelerationStructureKHR Handle = VK_NULL_HANDLE;
    if (vkCreateAccelerationStructureKHR(Device, &CreateInfo, nullptr, &Handle) != VK_SUCCESS)
    {
        return nullptr;
    }
    SetObjectDebugName(reinterpret_cast<uint64>(Handle), VK_OBJECT_TYPE_ACCELERATION_STRUCTURE_KHR, NameStr);

    const uint64 ScratchAllocSize = Sizes.buildScratchSize + MinASScratchAlignment;
    FRHIBufferRef Scratch = CreateBuffer({
        ScratchAllocSize, 0,
        EBufferUsageFlags::StorageBuffer | EBufferUsageFlags::ShaderDeviceAddress,
        NameStr + "_Scratch"
    });
    const uint64 AlignedScratchAddr = AlignUpU64(Scratch->GetDeviceAddress(), MinASScratchAlignment);

    VkAccelerationStructureDeviceAddressInfoKHR AddrInfo{};
    AddrInfo.sType = VK_STRUCTURE_TYPE_ACCELERATION_STRUCTURE_DEVICE_ADDRESS_INFO_KHR;
    AddrInfo.accelerationStructure = Handle;

    auto Out = std::make_shared<FVulkanAccelerationStructure>();
    Out->Handle = Handle;
    Out->StorageBuffer = std::move(Storage);
    Out->DeviceAddress = vkGetAccelerationStructureDeviceAddressKHR(Device, &AddrInfo);
    Out->Device = Device;
    Out->DebugName = NameStr;

    FPendingASBuild Pending;
    Pending.bIsTLAS = true;
    Pending.DstHandle = Handle;
    Pending.Geom = AsGeom;
    Pending.BuildInfo = BuildInfo;
    Pending.BuildInfo.dstAccelerationStructure = Handle;
    Pending.BuildInfo.scratchData.deviceAddress = AlignedScratchAddr;
    Pending.BuildInfo.pGeometries = nullptr; // Fixed up at record time
    Pending.PrimitiveCount = PrimCount;
    Pending.KeepAliveBuffers = { Scratch, InstBuf };
    Pending.KeepAliveAS = Out;
    {
        std::lock_guard Lock(PendingASMutex);
        PendingASBuilds.push_back(std::move(Pending));
    }
    return Out;
}

void FVulkanDynamicRHI::FlushPendingASBuilds(VkCommandBuffer Cmd)
{
    if (!Capabilities.bRayQuery || !vkCmdBuildAccelerationStructuresKHR)
    {
        return;
    }

    TArray<FPendingASBuild> LocalBuilds;
    {
        std::lock_guard Lock(PendingASMutex);
        if (PendingASBuilds.empty())
        {
            return;
        }
        LocalBuilds.swap(PendingASBuilds);
    }

    // Ensure prior compute skinning / staging transfer writes are visible to BLAS builds
    {
        VkMemoryBarrier2 PreBarrier{};
        PreBarrier.sType = VK_STRUCTURE_TYPE_MEMORY_BARRIER_2;
        PreBarrier.srcStageMask = VK_PIPELINE_STAGE_2_COMPUTE_SHADER_BIT | VK_PIPELINE_STAGE_2_TRANSFER_BIT;
        PreBarrier.srcAccessMask = VK_ACCESS_2_SHADER_WRITE_BIT | VK_ACCESS_2_TRANSFER_WRITE_BIT;
        PreBarrier.dstStageMask = VK_PIPELINE_STAGE_2_ACCELERATION_STRUCTURE_BUILD_BIT_KHR;
        PreBarrier.dstAccessMask = VK_ACCESS_2_ACCELERATION_STRUCTURE_READ_BIT_KHR | VK_ACCESS_2_SHADER_READ_BIT;
        VkDependencyInfo PreDep{};
        PreDep.sType = VK_STRUCTURE_TYPE_DEPENDENCY_INFO;
        PreDep.memoryBarrierCount = 1;
        PreDep.pMemoryBarriers = &PreBarrier;
        vkCmdPipelineBarrier2(Cmd, &PreDep);
    }

    bool bBuiltBLAS = false;
    for (auto& B : LocalBuilds)
    {
        if (B.bIsTLAS) continue;
        B.BuildInfo.dstAccelerationStructure = B.DstHandle;
        B.BuildInfo.pGeometries = &B.Geom;
        VkAccelerationStructureBuildRangeInfoKHR Range{};
        Range.primitiveCount = B.PrimitiveCount;
        const VkAccelerationStructureBuildRangeInfoKHR* RangePtr = &Range;
        vkCmdBuildAccelerationStructuresKHR(Cmd, 1, &B.BuildInfo, &RangePtr);
        bBuiltBLAS = true;
    }

    if (bBuiltBLAS)
    {
        VkMemoryBarrier2 Barrier{};
        Barrier.sType = VK_STRUCTURE_TYPE_MEMORY_BARRIER_2;
        Barrier.srcStageMask = VK_PIPELINE_STAGE_2_ACCELERATION_STRUCTURE_BUILD_BIT_KHR;
        Barrier.srcAccessMask = VK_ACCESS_2_ACCELERATION_STRUCTURE_WRITE_BIT_KHR;
        Barrier.dstStageMask = VK_PIPELINE_STAGE_2_ACCELERATION_STRUCTURE_BUILD_BIT_KHR |
                               VK_PIPELINE_STAGE_2_COMPUTE_SHADER_BIT |
                               VK_PIPELINE_STAGE_2_FRAGMENT_SHADER_BIT;
        Barrier.dstAccessMask = VK_ACCESS_2_ACCELERATION_STRUCTURE_READ_BIT_KHR;
        VkDependencyInfo Dep{};
        Dep.sType = VK_STRUCTURE_TYPE_DEPENDENCY_INFO;
        Dep.memoryBarrierCount = 1;
        Dep.pMemoryBarriers = &Barrier;
        vkCmdPipelineBarrier2(Cmd, &Dep);
    }

    bool bBuiltTLAS = false;
    for (auto& B : LocalBuilds)
    {
        if (!B.bIsTLAS) continue;
        B.BuildInfo.dstAccelerationStructure = B.DstHandle;
        B.BuildInfo.pGeometries = &B.Geom;
        VkAccelerationStructureBuildRangeInfoKHR Range{};
        Range.primitiveCount = B.PrimitiveCount;
        const VkAccelerationStructureBuildRangeInfoKHR* RangePtr = &Range;
        vkCmdBuildAccelerationStructuresKHR(Cmd, 1, &B.BuildInfo, &RangePtr);
        bBuiltTLAS = true;
    }

    if (bBuiltTLAS)
    {
        VkMemoryBarrier2 Barrier{};
        Barrier.sType = VK_STRUCTURE_TYPE_MEMORY_BARRIER_2;
        Barrier.srcStageMask = VK_PIPELINE_STAGE_2_ACCELERATION_STRUCTURE_BUILD_BIT_KHR;
        Barrier.srcAccessMask = VK_ACCESS_2_ACCELERATION_STRUCTURE_WRITE_BIT_KHR;
        Barrier.dstStageMask = VK_PIPELINE_STAGE_2_COMPUTE_SHADER_BIT |
                               VK_PIPELINE_STAGE_2_FRAGMENT_SHADER_BIT;
        Barrier.dstAccessMask = VK_ACCESS_2_ACCELERATION_STRUCTURE_READ_BIT_KHR;
        VkDependencyInfo Dep{};
        Dep.sType = VK_STRUCTURE_TYPE_DEPENDENCY_INFO;
        Dep.memoryBarrierCount = 1;
        Dep.pMemoryBarriers = &Barrier;
        vkCmdPipelineBarrier2(Cmd, &Dep);
    }

    // Keep scratch/instance buffers alive until GPU timeline finishes this command buffer
    EnqueueDeferredDeletion([Held = std::move(LocalBuilds)]() mutable {
        Held.clear();
    });
}

void FVulkanDynamicRHI::BindTopLevelAS(const FRHIAccelerationStructureRef& TLAS, uint32 Slot)
{
    if (!Capabilities.bRayQuery || !TLAS || BindlessDescriptorSet == VK_NULL_HANDLE)
    {
        return;
    }
    auto VkTLAS = std::static_pointer_cast<FVulkanAccelerationStructure>(TLAS);
    if (VkTLAS->Handle == VK_NULL_HANDLE)
    {
        return;
    }

    std::lock_guard Lock(BindlessDescriptorMutex);
    VkWriteDescriptorSetAccelerationStructureKHR AsWrite{};
    AsWrite.sType = VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET_ACCELERATION_STRUCTURE_KHR;
    AsWrite.accelerationStructureCount = 1;
    AsWrite.pAccelerationStructures = &VkTLAS->Handle;

    VkWriteDescriptorSet Write{};
    Write.sType = VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET;
    Write.pNext = &AsWrite;
    Write.dstSet = BindlessDescriptorSet;
    Write.dstBinding = 4;
    Write.dstArrayElement = Slot % GMaxFramesInFlight;
    Write.descriptorCount = 1;
    Write.descriptorType = VK_DESCRIPTOR_TYPE_ACCELERATION_STRUCTURE_KHR;
    vkUpdateDescriptorSets(Device, 1, &Write, 0, nullptr);
}
