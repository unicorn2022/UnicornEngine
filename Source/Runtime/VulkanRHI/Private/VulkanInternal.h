#pragma once

#include "VulkanDynamicRHI.h"

namespace VulkanInternal
{
    struct FBarrierState
    {
        VkPipelineStageFlags2 Stage = VK_PIPELINE_STAGE_2_TOP_OF_PIPE_BIT;
        VkAccessFlags2 Access = 0;
        VkImageLayout Layout = VK_IMAGE_LAYOUT_UNDEFINED;
    };

    inline FBarrierState ToSingleBarrierState(ERHIAccess Access, bool bIsDepth, bool bMeshShaderEnabled = true)
    {
        switch (Access)
        {
        case ERHIAccess::Present:
            return { VK_PIPELINE_STAGE_2_BOTTOM_OF_PIPE_BIT, 0, VK_IMAGE_LAYOUT_PRESENT_SRC_KHR };
        case ERHIAccess::CopySrc:
            return { VK_PIPELINE_STAGE_2_TRANSFER_BIT, VK_ACCESS_2_TRANSFER_READ_BIT, VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL };
        case ERHIAccess::CopyDst:
            return { VK_PIPELINE_STAGE_2_TRANSFER_BIT, VK_ACCESS_2_TRANSFER_WRITE_BIT, VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL };
        case ERHIAccess::RTV:
            return { VK_PIPELINE_STAGE_2_COLOR_ATTACHMENT_OUTPUT_BIT,
                     VK_ACCESS_2_COLOR_ATTACHMENT_READ_BIT | VK_ACCESS_2_COLOR_ATTACHMENT_WRITE_BIT,
                     VK_IMAGE_LAYOUT_COLOR_ATTACHMENT_OPTIMAL };
        case ERHIAccess::DSVWrite:
            return { VK_PIPELINE_STAGE_2_EARLY_FRAGMENT_TESTS_BIT | VK_PIPELINE_STAGE_2_LATE_FRAGMENT_TESTS_BIT,
                     VK_ACCESS_2_DEPTH_STENCIL_ATTACHMENT_READ_BIT | VK_ACCESS_2_DEPTH_STENCIL_ATTACHMENT_WRITE_BIT,
                     VK_IMAGE_LAYOUT_DEPTH_STENCIL_ATTACHMENT_OPTIMAL };
        case ERHIAccess::DSVRead:
            return { VK_PIPELINE_STAGE_2_EARLY_FRAGMENT_TESTS_BIT | VK_PIPELINE_STAGE_2_LATE_FRAGMENT_TESTS_BIT,
                     VK_ACCESS_2_DEPTH_STENCIL_ATTACHMENT_READ_BIT,
                     VK_IMAGE_LAYOUT_DEPTH_STENCIL_READ_ONLY_OPTIMAL };
        case ERHIAccess::SRVGraphics:
            return { VK_PIPELINE_STAGE_2_ALL_GRAPHICS_BIT,
                     VK_ACCESS_2_SHADER_SAMPLED_READ_BIT | VK_ACCESS_2_SHADER_STORAGE_READ_BIT,
                     bIsDepth ? VK_IMAGE_LAYOUT_DEPTH_STENCIL_READ_ONLY_OPTIMAL : VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL };
        case ERHIAccess::SRVTaskMesh:
            return { bMeshShaderEnabled
                         ? (VK_PIPELINE_STAGE_2_TASK_SHADER_BIT_EXT | VK_PIPELINE_STAGE_2_MESH_SHADER_BIT_EXT)
                         : VK_PIPELINE_STAGE_2_VERTEX_SHADER_BIT,
                     VK_ACCESS_2_SHADER_SAMPLED_READ_BIT | VK_ACCESS_2_SHADER_STORAGE_READ_BIT,
                     bIsDepth ? VK_IMAGE_LAYOUT_DEPTH_STENCIL_READ_ONLY_OPTIMAL : VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL };
        case ERHIAccess::SRVCompute:
            return { VK_PIPELINE_STAGE_2_COMPUTE_SHADER_BIT,
                     VK_ACCESS_2_SHADER_SAMPLED_READ_BIT | VK_ACCESS_2_SHADER_STORAGE_READ_BIT,
                     bIsDepth ? VK_IMAGE_LAYOUT_DEPTH_STENCIL_READ_ONLY_OPTIMAL : VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL };
        case ERHIAccess::UAVGraphics:
            return { VK_PIPELINE_STAGE_2_VERTEX_SHADER_BIT | VK_PIPELINE_STAGE_2_FRAGMENT_SHADER_BIT,
                     VK_ACCESS_2_SHADER_STORAGE_READ_BIT | VK_ACCESS_2_SHADER_STORAGE_WRITE_BIT,
                     VK_IMAGE_LAYOUT_GENERAL };
        case ERHIAccess::UAVCompute:
            return { VK_PIPELINE_STAGE_2_COMPUTE_SHADER_BIT,
                     VK_ACCESS_2_SHADER_STORAGE_READ_BIT | VK_ACCESS_2_SHADER_STORAGE_WRITE_BIT,
                     VK_IMAGE_LAYOUT_GENERAL };
        case ERHIAccess::VertexBuffer:
            return { VK_PIPELINE_STAGE_2_VERTEX_INPUT_BIT,
                     VK_ACCESS_2_VERTEX_ATTRIBUTE_READ_BIT,
                     VK_IMAGE_LAYOUT_UNDEFINED };
        case ERHIAccess::IndexBuffer:
            return { VK_PIPELINE_STAGE_2_INDEX_INPUT_BIT,
                     VK_ACCESS_2_INDEX_READ_BIT,
                     VK_IMAGE_LAYOUT_UNDEFINED };
        case ERHIAccess::IndirectArgs:
            return { VK_PIPELINE_STAGE_2_DRAW_INDIRECT_BIT,
                     VK_ACCESS_2_INDIRECT_COMMAND_READ_BIT,
                     VK_IMAGE_LAYOUT_UNDEFINED };
        case ERHIAccess::SwapchainAcquire:
            return { VK_PIPELINE_STAGE_2_COLOR_ATTACHMENT_OUTPUT_BIT,
                     0,
                     VK_IMAGE_LAYOUT_UNDEFINED };
        case ERHIAccess::Unknown:
        default:
            return { VK_PIPELINE_STAGE_2_TOP_OF_PIPE_BIT,
                     0,
                     VK_IMAGE_LAYOUT_UNDEFINED };
        }
    }

    inline FBarrierState ToBarrierState(ERHIAccess Access, bool bIsDepth, bool bMeshShaderEnabled = true)
    {
        const uint32 Mask = static_cast<uint32>(Access);
        if ((Mask & (Mask - 1u)) == 0u)
        {
            return ToSingleBarrierState(Access, bIsDepth, bMeshShaderEnabled);
        }

        FBarrierState Combined{};
        Combined.Stage = 0;
        Combined.Access = 0;
        Combined.Layout = VK_IMAGE_LAYOUT_UNDEFINED;
        bool bHasLayout = false;

        for (uint32 Bit = 1u; Bit <= static_cast<uint32>(ERHIAccess::SwapchainAcquire); Bit <<= 1u)
        {
            if ((Mask & Bit) == 0u) continue;
            const FBarrierState Part = ToSingleBarrierState(static_cast<ERHIAccess>(Bit), bIsDepth, bMeshShaderEnabled);
            Combined.Stage |= Part.Stage;
            Combined.Access |= Part.Access;
            if (Part.Layout != VK_IMAGE_LAYOUT_UNDEFINED)
            {
                if (!bHasLayout)
                {
                    Combined.Layout = Part.Layout;
                    bHasLayout = true;
                }
                else if (Combined.Layout != Part.Layout)
                {
                    Combined.Layout = VK_IMAGE_LAYOUT_GENERAL;
                }
            }
        }
        if (Combined.Stage == 0)
        {
            Combined.Stage = VK_PIPELINE_STAGE_2_TOP_OF_PIPE_BIT;
        }
        return Combined;
    }

    inline FBarrierState ToAliasingFallbackBarrierState(bool bMeshShaderEnabled = true)
    {
        VkPipelineStageFlags2 Stages =
            VK_PIPELINE_STAGE_2_COMPUTE_SHADER_BIT |
            VK_PIPELINE_STAGE_2_ALL_GRAPHICS_BIT |
            VK_PIPELINE_STAGE_2_TRANSFER_BIT;
        if (bMeshShaderEnabled)
        {
            Stages |= VK_PIPELINE_STAGE_2_TASK_SHADER_BIT_EXT | VK_PIPELINE_STAGE_2_MESH_SHADER_BIT_EXT;
        }
        return {
            Stages,
            VK_ACCESS_2_MEMORY_READ_BIT | VK_ACCESS_2_MEMORY_WRITE_BIT,
            VK_IMAGE_LAYOUT_UNDEFINED
        };
    }

    inline FBarrierState BufferUsageToBarrierState(EBufferUsageFlags Usage, bool bMeshShaderEnabled = true)
    {
        VkPipelineStageFlags2 Stages = 0;
        VkAccessFlags2 Access = 0;
        if (EnumHasAnyFlags(Usage, EBufferUsageFlags::VertexBuffer))
        {
            Stages |= VK_PIPELINE_STAGE_2_VERTEX_INPUT_BIT;
            Access |= VK_ACCESS_2_VERTEX_ATTRIBUTE_READ_BIT;
        }
        if (EnumHasAnyFlags(Usage, EBufferUsageFlags::IndexBuffer))
        {
            Stages |= VK_PIPELINE_STAGE_2_INDEX_INPUT_BIT;
            Access |= VK_ACCESS_2_INDEX_READ_BIT;
        }
        if (EnumHasAnyFlags(Usage, EBufferUsageFlags::IndirectBuffer))
        {
            Stages |= VK_PIPELINE_STAGE_2_DRAW_INDIRECT_BIT;
            Access |= VK_ACCESS_2_INDIRECT_COMMAND_READ_BIT;
        }
        if (EnumHasAnyFlags(Usage, EBufferUsageFlags::UniformBuffer))
        {
            Stages |= VK_PIPELINE_STAGE_2_COMPUTE_SHADER_BIT | VK_PIPELINE_STAGE_2_ALL_GRAPHICS_BIT;
            Access |= VK_ACCESS_2_UNIFORM_READ_BIT;
        }
        if (EnumHasAnyFlags(Usage, EBufferUsageFlags::StorageBuffer | EBufferUsageFlags::ShaderDeviceAddress))
        {
            Stages |= VK_PIPELINE_STAGE_2_COMPUTE_SHADER_BIT | VK_PIPELINE_STAGE_2_ALL_GRAPHICS_BIT;
            if (bMeshShaderEnabled)
            {
                Stages |= VK_PIPELINE_STAGE_2_TASK_SHADER_BIT_EXT | VK_PIPELINE_STAGE_2_MESH_SHADER_BIT_EXT;
            }
            Access |= VK_ACCESS_2_SHADER_STORAGE_READ_BIT | VK_ACCESS_2_SHADER_STORAGE_WRITE_BIT;
        }
        if (EnumHasAnyFlags(Usage, EBufferUsageFlags::AccelerationStructureInput))
        {
            Stages |= VK_PIPELINE_STAGE_2_ACCELERATION_STRUCTURE_BUILD_BIT_KHR;
            Access |= VK_ACCESS_2_SHADER_READ_BIT | VK_ACCESS_2_ACCELERATION_STRUCTURE_READ_BIT_KHR;
        }
        if (EnumHasAnyFlags(Usage, EBufferUsageFlags::TransferSrc | EBufferUsageFlags::TransferDst))
        {
            Stages |= VK_PIPELINE_STAGE_2_TRANSFER_BIT;
            Access |= VK_ACCESS_2_TRANSFER_READ_BIT | VK_ACCESS_2_TRANSFER_WRITE_BIT;
        }
        if (Stages == 0)
        {
            Stages = VK_PIPELINE_STAGE_2_COMPUTE_SHADER_BIT | VK_PIPELINE_STAGE_2_ALL_GRAPHICS_BIT | VK_PIPELINE_STAGE_2_TRANSFER_BIT;
            Access = VK_ACCESS_2_MEMORY_READ_BIT | VK_ACCESS_2_MEMORY_WRITE_BIT;
        }
        return { Stages, Access, VK_IMAGE_LAYOUT_UNDEFINED };
    }

    inline VkCompareOp ToVkCompareOp(ECompareOp Op)
    {
        switch (Op)
        {
        case ECompareOp::Always:         return VK_COMPARE_OP_ALWAYS;
        case ECompareOp::GreaterOrEqual: return VK_COMPARE_OP_GREATER_OR_EQUAL;
        case ECompareOp::Greater:        return VK_COMPARE_OP_GREATER;
        case ECompareOp::LessOrEqual:    return VK_COMPARE_OP_LESS_OR_EQUAL;
        case ECompareOp::Less:           return VK_COMPARE_OP_LESS;
        case ECompareOp::Equal:          return VK_COMPARE_OP_EQUAL;
        default:                         return VK_COMPARE_OP_GREATER_OR_EQUAL;
        }
    }

    inline VkAttachmentLoadOp ToVkLoadOp(ELoadOp Op)
    {
        switch (Op)
        {
        case ELoadOp::Load:     return VK_ATTACHMENT_LOAD_OP_LOAD;
        case ELoadOp::Clear:    return VK_ATTACHMENT_LOAD_OP_CLEAR;
        case ELoadOp::DontCare: return VK_ATTACHMENT_LOAD_OP_DONT_CARE;
        default:                return VK_ATTACHMENT_LOAD_OP_CLEAR;
        }
    }

    inline VkAttachmentStoreOp ToVkStoreOp(EStoreOp Op)
    {
        return (Op == EStoreOp::DontCare) ? VK_ATTACHMENT_STORE_OP_DONT_CARE : VK_ATTACHMENT_STORE_OP_STORE;
    }

    inline bool IsDepthFormat(EPixelFormat Format)
    {
        return Format == EPixelFormat::D32_SFLOAT || Format == EPixelFormat::D24_UNORM_S8_UINT;
    }

    VKAPI_ATTR VkBool32 VKAPI_CALL DebugCallback(
        VkDebugUtilsMessageSeverityFlagBitsEXT Severity,
        VkDebugUtilsMessageTypeFlagsEXT Type,
        const VkDebugUtilsMessengerCallbackDataEXT* Data,
        void* UserData);
}
