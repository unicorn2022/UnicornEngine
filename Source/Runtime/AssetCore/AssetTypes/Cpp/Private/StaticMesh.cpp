#include "StaticMesh.h"
#include "DynamicRHI.h"

void UStaticMesh::UploadToGPU(FDynamicRHI& RHI)
{
    if (!IsValid())
    {
        return;
    }

    const auto& LOD0 = RenderData.LODs[0];
    VertexBuffer = RHI.CreateBuffer(
        { LOD0.Vertices.size() * sizeof(FStaticMeshVertex), sizeof(FStaticMeshVertex),
          EBufferUsageFlags::VertexBuffer | EBufferUsageFlags::StorageBuffer | EBufferUsageFlags::ShaderDeviceAddress,
          Name + "_VB" },
        LOD0.Vertices.data());

    IndexBuffer = RHI.CreateBuffer(
        { LOD0.Indices.size() * sizeof(uint32), sizeof(uint32),
          EBufferUsageFlags::IndexBuffer | EBufferUsageFlags::StorageBuffer | EBufferUsageFlags::ShaderDeviceAddress,
          Name + "_IB" },
        LOD0.Indices.data());
}
