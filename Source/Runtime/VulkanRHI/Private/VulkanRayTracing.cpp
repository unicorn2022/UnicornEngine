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
        const uint64 ASBytes = StorageBuffer ? StorageBuffer->GetSize() : 0ull;
        FRHIBufferRef KeepStorage = std::move(StorageBuffer);
        VkRHI->EnqueueDeferredDeletion([VkRHI, Dev, AS, ASBytes, KeepStorage]() mutable {
            if (Dev != VK_NULL_HANDLE && AS != VK_NULL_HANDLE && vkDestroyAccelerationStructureKHR)
            {
                vkDestroyAccelerationStructureKHR(Dev, AS, nullptr);
            }
            if (GDynamicRHI == VkRHI && ASBytes > 0)
            {
                VkRHI->LiveASStorageBytes.fetch_sub(ASBytes, std::memory_order_relaxed);
            }
            KeepStorage.reset();
        });
    }
}

bool FVulkanDynamicRHI::EnsureFrameASScratchSpace(FFrameSync& Sync, uint64 NeededBytes, uint64 Alignment, uint64& OutDeviceAddress)
{
    if (NeededBytes == 0 || Allocator == VK_NULL_HANDLE)
    {
        return false;
    }
    const uint64 Align = std::max<uint64>(Alignment, MinASScratchAlignment);
    const uint64 AlignedHead = AlignUpU64(Sync.ASScratchHead, Align);
    if (Sync.ASScratchBuffer && Sync.ASScratchBuffer->GetDeviceAddress() != 0 &&
        AlignedHead + NeededBytes <= Sync.ASScratchBuffer->GetSize())
    {
        OutDeviceAddress = Sync.ASScratchBuffer->GetDeviceAddress() + AlignedHead;
        Sync.ASScratchHead = AlignedHead + NeededBytes;
        return true;
    }

    const uint64 OldCap = Sync.ASScratchBuffer ? Sync.ASScratchBuffer->GetSize() : 0ull;
    const uint64 MinAlloc = AlignUpU64(NeededBytes + Align, 1024ull * 1024ull);
    const uint64 NewCap = std::max<uint64>(static_cast<uint64>(OldCap) * 2ull, std::max<uint64>(MinAlloc, 16ull * 1024ull * 1024ull));

    if (Sync.ASScratchBuffer)
    {
        FRHIBufferRef OldBuf = std::move(Sync.ASScratchBuffer);
        EnqueueDeferredDeletion([OldBuf = std::move(OldBuf)]() mutable {
            OldBuf.reset();
        });
    }

    Sync.ASScratchBuffer = CreateBuffer({
        NewCap, 0,
        EBufferUsageFlags::AccelerationStructureScratch,
        "ASScratch_Pool"
    });
    if (!Sync.ASScratchBuffer || Sync.ASScratchBuffer->GetDeviceAddress() == 0)
    {
        Sync.ASScratchBuffer.reset();
        Sync.ASScratchHead = 0;
        return false;
    }

    const uint64 BaseAddr = Sync.ASScratchBuffer->GetDeviceAddress();
    const uint64 AlignedBase = AlignUpU64(BaseAddr, Align);
    const uint64 BasePad = AlignedBase - BaseAddr;
    OutDeviceAddress = AlignedBase;
    Sync.ASScratchHead = BasePad + NeededBytes;
    return true;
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

    VkBuildAccelerationStructureFlagsKHR BuildFlags = Geom.bPreferFastBuild
        ? VK_BUILD_ACCELERATION_STRUCTURE_PREFER_FAST_BUILD_BIT_KHR
        : VK_BUILD_ACCELERATION_STRUCTURE_PREFER_FAST_TRACE_BIT_KHR;
    if (Geom.bAllowUpdate)
    {
        BuildFlags |= VK_BUILD_ACCELERATION_STRUCTURE_ALLOW_UPDATE_BIT_KHR;
    }

    VkAccelerationStructureBuildGeometryInfoKHR BuildInfo{};
    BuildInfo.sType = VK_STRUCTURE_TYPE_ACCELERATION_STRUCTURE_BUILD_GEOMETRY_INFO_KHR;
    BuildInfo.type = VK_ACCELERATION_STRUCTURE_TYPE_BOTTOM_LEVEL_KHR;
    BuildInfo.flags = BuildFlags;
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
    if (CompletedFrames.load(std::memory_order_relaxed) >= 5)
    {
        SteadyStateASCreateCount.fetch_add(1, std::memory_order_relaxed);
    }
    SetObjectDebugName(reinterpret_cast<uint64>(Handle), VK_OBJECT_TYPE_ACCELERATION_STRUCTURE_KHR, NameStr);

    VkAccelerationStructureDeviceAddressInfoKHR AddrInfo{};
    AddrInfo.sType = VK_STRUCTURE_TYPE_ACCELERATION_STRUCTURE_DEVICE_ADDRESS_INFO_KHR;
    AddrInfo.accelerationStructure = Handle;

    auto Out = std::make_shared<FVulkanAccelerationStructure>();
    Out->Handle = Handle;
    Out->StorageBuffer = std::move(Storage);
    if (Out->StorageBuffer)
    {
        LiveASStorageBytes.fetch_add(Out->StorageBuffer->GetSize(), std::memory_order_relaxed);
    }
    Out->DeviceAddress = vkGetAccelerationStructureDeviceAddressKHR(Device, &AddrInfo);
    Out->Device = Device;
    Out->bIsTLAS = false;
    Out->bAllowUpdate = Geom.bAllowUpdate;
    Out->bPreferFastBuild = Geom.bPreferFastBuild;
    Out->bOpaque = Geom.bOpaque;
    Out->MaxPrimitiveCapacity = Geom.TriangleCount;
    Out->VertexCount = Geom.VertexCount;
    Out->BuildScratchSize = Sizes.buildScratchSize;
    Out->UpdateScratchSize = Sizes.updateScratchSize;
    Out->DebugName = NameStr;

    FPendingASBuild Pending;
    Pending.bIsTLAS = false;
    Pending.bIsUpdate = false;
    Pending.DstHandle = Handle;
    Pending.Geom = AsGeom;
    Pending.BuildInfo = BuildInfo;
    Pending.BuildInfo.dstAccelerationStructure = Handle;
    Pending.BuildInfo.pGeometries = nullptr; // Fixed up at record time
    Pending.PrimitiveCount = Geom.TriangleCount;
    Pending.RequiredScratchSize = Sizes.buildScratchSize;
    Pending.KeepAliveBuffers = { Geom.VertexBuffer, Geom.IndexBuffer };
    Pending.KeepAliveAS = Out;
    {
        std::lock_guard Lock(PendingASMutex);
        Pending.BatchId = CurrentASEpoch;
        PendingASBuilds.push_back(std::move(Pending));
    }
    return Out;
}

bool FVulkanDynamicRHI::UpdateBottomLevelAS(const FRHIAccelerationStructureRef& ExistingBLAS, const FRHIBLASGeometryDesc& Geom)
{
    if (!Capabilities.bRayQuery || !ExistingBLAS || !Geom.VertexBuffer || !Geom.IndexBuffer ||
        Geom.TriangleCount == 0 || Geom.VertexCount == 0 || !vkCmdBuildAccelerationStructuresKHR)
    {
        return false;
    }

    auto VkBLAS = std::static_pointer_cast<FVulkanAccelerationStructure>(ExistingBLAS);
    if (VkBLAS->Handle == VK_NULL_HANDLE || VkBLAS->bIsTLAS || !VkBLAS->bAllowUpdate ||
        VkBLAS->MaxPrimitiveCapacity != Geom.TriangleCount ||
        VkBLAS->VertexCount != Geom.VertexCount ||
        VkBLAS->bOpaque != Geom.bOpaque)
    {
        return false;
    }

    const uint64 VBAddr = Geom.VertexBuffer->GetDeviceAddress() + Geom.VertexOffsetBytes;
    const uint64 IBAddr = Geom.IndexBuffer->GetDeviceAddress() + Geom.IndexOffsetBytes;
    if (VBAddr == 0 || IBAddr == 0)
    {
        return false;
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
    AsGeom.flags = VkBLAS->bOpaque ? VK_GEOMETRY_OPAQUE_BIT_KHR : 0u;
    AsGeom.geometry.triangles = Tris;

    VkBuildAccelerationStructureFlagsKHR BuildFlags = VkBLAS->bPreferFastBuild
        ? VK_BUILD_ACCELERATION_STRUCTURE_PREFER_FAST_BUILD_BIT_KHR
        : VK_BUILD_ACCELERATION_STRUCTURE_PREFER_FAST_TRACE_BIT_KHR;
    BuildFlags |= VK_BUILD_ACCELERATION_STRUCTURE_ALLOW_UPDATE_BIT_KHR;

    VkAccelerationStructureBuildGeometryInfoKHR BuildInfo{};
    BuildInfo.sType = VK_STRUCTURE_TYPE_ACCELERATION_STRUCTURE_BUILD_GEOMETRY_INFO_KHR;
    BuildInfo.type = VK_ACCELERATION_STRUCTURE_TYPE_BOTTOM_LEVEL_KHR;
    BuildInfo.flags = BuildFlags;
    BuildInfo.mode = VK_BUILD_ACCELERATION_STRUCTURE_MODE_UPDATE_KHR;
    BuildInfo.srcAccelerationStructure = VkBLAS->Handle;
    BuildInfo.dstAccelerationStructure = VkBLAS->Handle;
    BuildInfo.geometryCount = 1;
    BuildInfo.pGeometries = &AsGeom;

    FPendingASBuild Pending;
    Pending.bIsTLAS = false;
    Pending.bIsUpdate = true;
    Pending.DstHandle = VkBLAS->Handle;
    Pending.Geom = AsGeom;
    Pending.BuildInfo = BuildInfo;
    Pending.BuildInfo.pGeometries = nullptr;
    Pending.PrimitiveCount = Geom.TriangleCount;
    Pending.RequiredScratchSize = std::max<uint64>(VkBLAS->UpdateScratchSize, 256ull);
    Pending.KeepAliveBuffers = { Geom.VertexBuffer, Geom.IndexBuffer };
    Pending.KeepAliveAS = ExistingBLAS;
    {
        std::lock_guard Lock(PendingASMutex);
        Pending.BatchId = CurrentASEpoch;
        PendingASBuilds.push_back(std::move(Pending));
    }
    return true;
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

    VkAccelerationStructureGeometryInstancesDataKHR InstData{};
    InstData.sType = VK_STRUCTURE_TYPE_ACCELERATION_STRUCTURE_GEOMETRY_INSTANCES_DATA_KHR;
    InstData.arrayOfPointers = VK_FALSE;
    InstData.data.deviceAddress = 0; // Filled from Sync.StagingBuffer in FlushPendingASBuilds

    VkAccelerationStructureGeometryKHR AsGeom{};
    AsGeom.sType = VK_STRUCTURE_TYPE_ACCELERATION_STRUCTURE_GEOMETRY_KHR;
    AsGeom.geometryType = VK_GEOMETRY_TYPE_INSTANCES_KHR;
    AsGeom.geometry.instances = InstData;

    VkAccelerationStructureBuildGeometryInfoKHR BuildInfo{};
    BuildInfo.sType = VK_STRUCTURE_TYPE_ACCELERATION_STRUCTURE_BUILD_GEOMETRY_INFO_KHR;
    BuildInfo.type = VK_ACCELERATION_STRUCTURE_TYPE_TOP_LEVEL_KHR;
    BuildInfo.flags = VK_BUILD_ACCELERATION_STRUCTURE_PREFER_FAST_BUILD_BIT_KHR |
                      VK_BUILD_ACCELERATION_STRUCTURE_ALLOW_UPDATE_BIT_KHR;
    BuildInfo.mode = VK_BUILD_ACCELERATION_STRUCTURE_MODE_BUILD_KHR;
    BuildInfo.geometryCount = 1;
    BuildInfo.pGeometries = &AsGeom;

    const uint32 PrimCount = static_cast<uint32>(Instances.size());
    VkAccelerationStructureBuildSizesInfoKHR Sizes{};
    Sizes.sType = VK_STRUCTURE_TYPE_ACCELERATION_STRUCTURE_BUILD_SIZES_INFO_KHR;
    vkGetAccelerationStructureBuildSizesKHR(
        Device, VK_ACCELERATION_STRUCTURE_BUILD_TYPE_DEVICE_KHR,
        &BuildInfo, &PrimCount, &Sizes);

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
    CreateInfo.type = VK_ACCELERATION_STRUCTURE_TYPE_TOP_LEVEL_KHR;

    VkAccelerationStructureKHR Handle = VK_NULL_HANDLE;
    if (vkCreateAccelerationStructureKHR(Device, &CreateInfo, nullptr, &Handle) != VK_SUCCESS)
    {
        return nullptr;
    }
    if (CompletedFrames.load(std::memory_order_relaxed) >= 5)
    {
        SteadyStateASCreateCount.fetch_add(1, std::memory_order_relaxed);
    }
    SetObjectDebugName(reinterpret_cast<uint64>(Handle), VK_OBJECT_TYPE_ACCELERATION_STRUCTURE_KHR, NameStr);

    VkAccelerationStructureDeviceAddressInfoKHR AddrInfo{};
    AddrInfo.sType = VK_STRUCTURE_TYPE_ACCELERATION_STRUCTURE_DEVICE_ADDRESS_INFO_KHR;
    AddrInfo.accelerationStructure = Handle;

    auto Out = std::make_shared<FVulkanAccelerationStructure>();
    Out->Handle = Handle;
    Out->StorageBuffer = std::move(Storage);
    if (Out->StorageBuffer)
    {
        LiveASStorageBytes.fetch_add(Out->StorageBuffer->GetSize(), std::memory_order_relaxed);
    }
    Out->DeviceAddress = vkGetAccelerationStructureDeviceAddressKHR(Device, &AddrInfo);
    Out->Device = Device;
    Out->bIsTLAS = true;
    Out->bAllowUpdate = true;
    Out->bPreferFastBuild = true;
    Out->MaxPrimitiveCapacity = PrimCount;
    Out->BuildScratchSize = Sizes.buildScratchSize;
    Out->UpdateScratchSize = Sizes.updateScratchSize;
    Out->DebugName = NameStr;

    FPendingASBuild Pending;
    Pending.bIsTLAS = true;
    Pending.bIsUpdate = false;
    Pending.DstHandle = Handle;
    Pending.Geom = AsGeom;
    Pending.BuildInfo = BuildInfo;
    Pending.BuildInfo.dstAccelerationStructure = Handle;
    Pending.BuildInfo.pGeometries = nullptr; // Fixed up at record time
    Pending.PrimitiveCount = PrimCount;
    Pending.RequiredScratchSize = Sizes.buildScratchSize;
    Pending.TLASInstancesCPU = std::move(VkInsts);
    Pending.KeepAliveAS = Out;
    {
        std::lock_guard Lock(PendingASMutex);
        Pending.BatchId = CurrentASEpoch;
        PendingASBuilds.push_back(std::move(Pending));
    }
    return Out;
}

bool FVulkanDynamicRHI::UpdateTopLevelAS(const FRHIAccelerationStructureRef& ExistingTLAS, TSpan<const FRHITLASInstanceDesc> Instances)
{
    if (!Capabilities.bRayQuery || !ExistingTLAS || Instances.empty() || !vkCmdBuildAccelerationStructuresKHR)
    {
        return false;
    }

    auto VkTLAS = std::static_pointer_cast<FVulkanAccelerationStructure>(ExistingTLAS);
    const uint32 PrimCount = static_cast<uint32>(Instances.size());
    if (VkTLAS->Handle == VK_NULL_HANDLE || !VkTLAS->bIsTLAS || !VkTLAS->bAllowUpdate ||
        VkTLAS->MaxPrimitiveCapacity != PrimCount)
    {
        return false;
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

    VkAccelerationStructureGeometryInstancesDataKHR InstData{};
    InstData.sType = VK_STRUCTURE_TYPE_ACCELERATION_STRUCTURE_GEOMETRY_INSTANCES_DATA_KHR;
    InstData.arrayOfPointers = VK_FALSE;
    InstData.data.deviceAddress = 0;

    VkAccelerationStructureGeometryKHR AsGeom{};
    AsGeom.sType = VK_STRUCTURE_TYPE_ACCELERATION_STRUCTURE_GEOMETRY_KHR;
    AsGeom.geometryType = VK_GEOMETRY_TYPE_INSTANCES_KHR;
    AsGeom.geometry.instances = InstData;

    VkAccelerationStructureBuildGeometryInfoKHR BuildInfo{};
    BuildInfo.sType = VK_STRUCTURE_TYPE_ACCELERATION_STRUCTURE_BUILD_GEOMETRY_INFO_KHR;
    BuildInfo.type = VK_ACCELERATION_STRUCTURE_TYPE_TOP_LEVEL_KHR;
    BuildInfo.flags = VK_BUILD_ACCELERATION_STRUCTURE_PREFER_FAST_BUILD_BIT_KHR |
                      VK_BUILD_ACCELERATION_STRUCTURE_ALLOW_UPDATE_BIT_KHR;
    BuildInfo.mode = VK_BUILD_ACCELERATION_STRUCTURE_MODE_UPDATE_KHR;
    BuildInfo.srcAccelerationStructure = VkTLAS->Handle;
    BuildInfo.dstAccelerationStructure = VkTLAS->Handle;
    BuildInfo.geometryCount = 1;
    BuildInfo.pGeometries = &AsGeom;

    FPendingASBuild Pending;
    Pending.bIsTLAS = true;
    Pending.bIsUpdate = true;
    Pending.DstHandle = VkTLAS->Handle;
    Pending.Geom = AsGeom;
    Pending.BuildInfo = BuildInfo;
    Pending.BuildInfo.pGeometries = nullptr;
    Pending.PrimitiveCount = PrimCount;
    Pending.RequiredScratchSize = std::max<uint64>(VkTLAS->UpdateScratchSize, 256ull);
    Pending.TLASInstancesCPU = std::move(VkInsts);
    Pending.KeepAliveAS = ExistingTLAS;
    {
        std::lock_guard Lock(PendingASMutex);
        Pending.BatchId = CurrentASEpoch;
        PendingASBuilds.push_back(std::move(Pending));
    }
    return true;
}

uint64 FVulkanDynamicRHI::SealPendingASBatch()
{
    std::lock_guard Lock(PendingASMutex);
    return CurrentASEpoch++;
}

void FVulkanDynamicRHI::FlushPendingASBuilds(VkCommandBuffer Cmd, FFrameSync& Sync, uint64 MaxBatchId)
{
    if (!Capabilities.bRayQuery || !vkCmdBuildAccelerationStructuresKHR || MaxBatchId == 0)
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
        TArray<FPendingASBuild> Remaining;
        Remaining.reserve(PendingASBuilds.size());
        for (auto& B : PendingASBuilds)
        {
            if (B.BatchId <= MaxBatchId)
            {
                LocalBuilds.push_back(std::move(B));
            }
            else
            {
                Remaining.push_back(std::move(B));
            }
        }
        PendingASBuilds.swap(Remaining);
        if (LocalBuilds.empty())
        {
            return;
        }
    }

    // Ensure prior compute skinning, staging transfers, host writes, and previous AS reads/writes are visible
    {
        VkMemoryBarrier2 PreBarrier{};
        PreBarrier.sType = VK_STRUCTURE_TYPE_MEMORY_BARRIER_2;
        PreBarrier.srcStageMask = VK_PIPELINE_STAGE_2_COMPUTE_SHADER_BIT |
                                  VK_PIPELINE_STAGE_2_TRANSFER_BIT |
                                  VK_PIPELINE_STAGE_2_HOST_BIT |
                                  VK_PIPELINE_STAGE_2_ACCELERATION_STRUCTURE_BUILD_BIT_KHR |
                                  VK_PIPELINE_STAGE_2_FRAGMENT_SHADER_BIT;
        PreBarrier.srcAccessMask = VK_ACCESS_2_SHADER_WRITE_BIT |
                                   VK_ACCESS_2_TRANSFER_WRITE_BIT |
                                   VK_ACCESS_2_HOST_WRITE_BIT |
                                   VK_ACCESS_2_ACCELERATION_STRUCTURE_WRITE_BIT_KHR |
                                   VK_ACCESS_2_ACCELERATION_STRUCTURE_READ_BIT_KHR;
        PreBarrier.dstStageMask = VK_PIPELINE_STAGE_2_ACCELERATION_STRUCTURE_BUILD_BIT_KHR;
        PreBarrier.dstAccessMask = VK_ACCESS_2_ACCELERATION_STRUCTURE_READ_BIT_KHR |
                                   VK_ACCESS_2_ACCELERATION_STRUCTURE_WRITE_BIT_KHR |
                                   VK_ACCESS_2_SHADER_READ_BIT;
        VkDependencyInfo PreDep{};
        PreDep.sType = VK_STRUCTURE_TYPE_DEPENDENCY_INFO;
        PreDep.memoryBarrierCount = 1;
        PreDep.pMemoryBarriers = &PreBarrier;
        vkCmdPipelineBarrier2(Cmd, &PreDep);
    }

    bool bBuiltBLAS = false;
    TArray<VkAccelerationStructureKHR> SeenBLASHandles;
    TArray<std::pair<uint64, uint64>> UsedBLASScratchRanges;
    for (auto& B : LocalBuilds)
    {
        if (B.bIsTLAS) continue;
        const uint64 ScratchSize = std::max<uint64>(B.RequiredScratchSize, 256ull);
        uint64 ScratchAddr = 0;
        if (!EnsureFrameASScratchSpace(Sync, ScratchSize, MinASScratchAlignment, ScratchAddr))
        {
            UNICORN_LOG(LogVulkanRHI, Error, "AS Scratch 池分配失败 (BLAS=%llu B)", static_cast<unsigned long long>(B.RequiredScratchSize));
            continue;
        }
        const uint64 ScratchEnd = ScratchAddr + ScratchSize;
        bool bNeedsInterBarrier = false;
        if (std::find(SeenBLASHandles.begin(), SeenBLASHandles.end(), B.DstHandle) != SeenBLASHandles.end())
        {
            bNeedsInterBarrier = true;
        }
        else
        {
            for (const auto& Range : UsedBLASScratchRanges)
            {
                if (ScratchAddr < Range.second && ScratchEnd > Range.first)
                {
                    bNeedsInterBarrier = true;
                    break;
                }
            }
        }
        if (bNeedsInterBarrier)
        {
            // Serialize WAW hazards when updating the same dynamic/skinned BLAS or overlapping scratch memory
            VkMemoryBarrier2 InterBarrier{};
            InterBarrier.sType = VK_STRUCTURE_TYPE_MEMORY_BARRIER_2;
            InterBarrier.srcStageMask = VK_PIPELINE_STAGE_2_ACCELERATION_STRUCTURE_BUILD_BIT_KHR;
            InterBarrier.srcAccessMask = VK_ACCESS_2_ACCELERATION_STRUCTURE_WRITE_BIT_KHR;
            InterBarrier.dstStageMask = VK_PIPELINE_STAGE_2_ACCELERATION_STRUCTURE_BUILD_BIT_KHR;
            InterBarrier.dstAccessMask = VK_ACCESS_2_ACCELERATION_STRUCTURE_READ_BIT_KHR | VK_ACCESS_2_ACCELERATION_STRUCTURE_WRITE_BIT_KHR;
            VkDependencyInfo InterDep{};
            InterDep.sType = VK_STRUCTURE_TYPE_DEPENDENCY_INFO;
            InterDep.memoryBarrierCount = 1;
            InterDep.pMemoryBarriers = &InterBarrier;
            vkCmdPipelineBarrier2(Cmd, &InterDep);
            SeenBLASHandles.clear();
            UsedBLASScratchRanges.clear();
        }
        B.BuildInfo.dstAccelerationStructure = B.DstHandle;
        B.BuildInfo.srcAccelerationStructure = B.bIsUpdate ? B.DstHandle : VK_NULL_HANDLE;
        B.BuildInfo.scratchData.deviceAddress = ScratchAddr;
        B.BuildInfo.pGeometries = &B.Geom;
        VkAccelerationStructureBuildRangeInfoKHR Range{};
        Range.primitiveCount = B.PrimitiveCount;
        const VkAccelerationStructureBuildRangeInfoKHR* RangePtr = &Range;
        vkCmdBuildAccelerationStructuresKHR(Cmd, 1, &B.BuildInfo, &RangePtr);
        SeenBLASHandles.push_back(B.DstHandle);
        UsedBLASScratchRanges.push_back({ ScratchAddr, ScratchEnd });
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
        if (!B.bIsTLAS || B.TLASInstancesCPU.empty()) continue;
        const uint64 InstBytes = static_cast<uint64>(B.TLASInstancesCPU.size() * sizeof(VkAccelerationStructureInstanceKHR));
        uint64 InstOffset = 0;
        if (!EnsureFrameStagingSpace(Sync, InstBytes, 16ull, InstOffset) || Sync.StagingDeviceAddress == 0)
        {
            UNICORN_LOG(LogVulkanRHI, Error, "TLAS 实例 Staging 切片分配失败 (%llu B)", static_cast<unsigned long long>(InstBytes));
            continue;
        }
        std::memcpy(static_cast<uint8*>(Sync.StagingMappedPtr) + InstOffset, B.TLASInstancesCPU.data(), static_cast<size_t>(InstBytes));
        vmaFlushAllocation(Allocator, Sync.StagingAllocation, InstOffset, InstBytes);
        B.Geom.geometry.instances.data.deviceAddress = Sync.StagingDeviceAddress + InstOffset;

        uint64 ScratchAddr = 0;
        if (!EnsureFrameASScratchSpace(Sync, std::max<uint64>(B.RequiredScratchSize, 256ull), MinASScratchAlignment, ScratchAddr))
        {
            UNICORN_LOG(LogVulkanRHI, Error, "AS Scratch 池分配失败 (TLAS=%llu B)", static_cast<unsigned long long>(B.RequiredScratchSize));
            continue;
        }
        if (bBuiltTLAS)
        {
            // Serialize consecutive TLAS builds/updates targeting the same acceleration structure
            VkMemoryBarrier2 InterBarrier{};
            InterBarrier.sType = VK_STRUCTURE_TYPE_MEMORY_BARRIER_2;
            InterBarrier.srcStageMask = VK_PIPELINE_STAGE_2_ACCELERATION_STRUCTURE_BUILD_BIT_KHR;
            InterBarrier.srcAccessMask = VK_ACCESS_2_ACCELERATION_STRUCTURE_WRITE_BIT_KHR;
            InterBarrier.dstStageMask = VK_PIPELINE_STAGE_2_ACCELERATION_STRUCTURE_BUILD_BIT_KHR;
            InterBarrier.dstAccessMask = VK_ACCESS_2_ACCELERATION_STRUCTURE_READ_BIT_KHR | VK_ACCESS_2_ACCELERATION_STRUCTURE_WRITE_BIT_KHR;
            VkDependencyInfo InterDep{};
            InterDep.sType = VK_STRUCTURE_TYPE_DEPENDENCY_INFO;
            InterDep.memoryBarrierCount = 1;
            InterDep.pMemoryBarriers = &InterBarrier;
            vkCmdPipelineBarrier2(Cmd, &InterDep);
        }
        B.BuildInfo.dstAccelerationStructure = B.DstHandle;
        B.BuildInfo.srcAccelerationStructure = B.bIsUpdate ? B.DstHandle : VK_NULL_HANDLE;
        B.BuildInfo.scratchData.deviceAddress = ScratchAddr;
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

    // Keep source VB/IB and AS handles alive until GPU timeline finishes this command buffer
    EnqueueDeferredDeletion([Held = std::move(LocalBuilds)]() mutable {
        Held.clear();
    });
}

void FVulkanDynamicRHI::BindTopLevelAS(const FRHIAccelerationStructureRef& TLAS, uint32 Slot)
{
    if (!Capabilities.bRayQuery || !TLAS)
    {
        return;
    }
    const uint32 SafeSlot = Slot % GMaxFramesInFlight;
    if (PerFrameASDescriptorSets[SafeSlot] == VK_NULL_HANDLE)
    {
        return;
    }
    auto VkTLAS = std::static_pointer_cast<FVulkanAccelerationStructure>(TLAS);
    if (VkTLAS->Handle == VK_NULL_HANDLE)
    {
        return;
    }

    std::lock_guard Lock(BindlessDescriptorMutex);
    if (BoundTLASHandles[SafeSlot] == VkTLAS->Handle)
    {
        return;
    }
    BoundTLASHandles[SafeSlot] = VkTLAS->Handle;

    VkWriteDescriptorSetAccelerationStructureKHR AsWrite{};
    AsWrite.sType = VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET_ACCELERATION_STRUCTURE_KHR;
    AsWrite.accelerationStructureCount = 1;
    AsWrite.pAccelerationStructures = &VkTLAS->Handle;

    VkWriteDescriptorSet Write{};
    Write.sType = VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET;
    Write.pNext = &AsWrite;
    Write.dstSet = PerFrameASDescriptorSets[SafeSlot];
    Write.dstBinding = 0;
    Write.dstArrayElement = SafeSlot;
    Write.descriptorCount = 1;
    Write.descriptorType = VK_DESCRIPTOR_TYPE_ACCELERATION_STRUCTURE_KHR;
    vkUpdateDescriptorSets(Device, 1, &Write, 0, nullptr);
}
