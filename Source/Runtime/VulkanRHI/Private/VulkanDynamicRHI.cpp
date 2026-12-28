#include "VulkanDynamicRHI.h"

#include <SDL.h>
#include <SDL_vulkan.h>

DEFINE_LOG_CATEGORY(LogVulkanRHI);

namespace
{
    VKAPI_ATTR VkBool32 VKAPI_CALL DebugCallback(
        VkDebugUtilsMessageSeverityFlagBitsEXT Severity,
        VkDebugUtilsMessageTypeFlagsEXT Type,
        const VkDebugUtilsMessengerCallbackDataEXT* Data,
        void* UserData)
    {
        auto* RHI = static_cast<FVulkanDynamicRHI*>(UserData);
        if (Severity >= VK_DEBUG_UTILS_MESSAGE_SEVERITY_ERROR_BIT_EXT)
        {
            const bool bIsValidationOrPerf = (Type & (VK_DEBUG_UTILS_MESSAGE_TYPE_VALIDATION_BIT_EXT | VK_DEBUG_UTILS_MESSAGE_TYPE_PERFORMANCE_BIT_EXT)) != 0;
            if (RHI && bIsValidationOrPerf)
            {
                RHI->ValidationErrors.fetch_add(1, std::memory_order_relaxed);
            }
            UNICORN_LOG(LogVulkanRHI, Error, "[%s] %s",
                bIsValidationOrPerf ? "Validation" : "Loader", Data->pMessage);
        }
        else if (Severity >= VK_DEBUG_UTILS_MESSAGE_SEVERITY_WARNING_BIT_EXT)
        {
            UNICORN_LOG(LogVulkanRHI, Warning, "[Validation] %s", Data->pMessage);
        }
        return VK_FALSE;
    }

    struct FBarrierState
    {
        VkPipelineStageFlags2 Stage = VK_PIPELINE_STAGE_2_TOP_OF_PIPE_BIT;
        VkAccessFlags2 Access = 0;
        VkImageLayout Layout = VK_IMAGE_LAYOUT_UNDEFINED;
    };

    FBarrierState ToBarrierState(ERHIAccess Access, bool bIsDepth)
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
            return { VK_PIPELINE_STAGE_2_VERTEX_SHADER_BIT | VK_PIPELINE_STAGE_2_FRAGMENT_SHADER_BIT,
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
        default:
            return { VK_PIPELINE_STAGE_2_ALL_COMMANDS_BIT,
                     VK_ACCESS_2_MEMORY_READ_BIT | VK_ACCESS_2_MEMORY_WRITE_BIT,
                     VK_IMAGE_LAYOUT_UNDEFINED };
        }
    }

    VkCompareOp ToVkCompareOp(ECompareOp Op)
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

    VkAttachmentLoadOp ToVkLoadOp(ELoadOp Op)
    {
        switch (Op)
        {
        case ELoadOp::Load:     return VK_ATTACHMENT_LOAD_OP_LOAD;
        case ELoadOp::Clear:    return VK_ATTACHMENT_LOAD_OP_CLEAR;
        case ELoadOp::DontCare: return VK_ATTACHMENT_LOAD_OP_DONT_CARE;
        default:                return VK_ATTACHMENT_LOAD_OP_CLEAR;
        }
    }

    VkAttachmentStoreOp ToVkStoreOp(EStoreOp Op)
    {
        return (Op == EStoreOp::DontCare) ? VK_ATTACHMENT_STORE_OP_DONT_CARE : VK_ATTACHMENT_STORE_OP_STORE;
    }

    bool IsDepthFormat(EPixelFormat Format)
    {
        return Format == EPixelFormat::D32_SFLOAT || Format == EPixelFormat::D24_UNORM_S8_UINT;
    }
}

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
        VkRHI->EnqueueDeferredDeletion([VkRHI, Alloc, B, A, Slot]() {
            if (Alloc && B != VK_NULL_HANDLE)
            {
                vmaDestroyBuffer(Alloc, B, A);
            }
            if (GDynamicRHI == VkRHI && VkRHI->Device != VK_NULL_HANDLE)
            {
                VkRHI->FreeBindlessStorageBufferSlot(Slot);
            }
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
        uint32 TexSlot = BindlessIndex;
        TArray<uint32> UavSlots = std::move(MipBindlessUAVIndices);
        uint32 FallbackUavSlot = UavSlots.empty() ? BindlessUAVIndex : UINT32_MAX;
        VkRHI->EnqueueDeferredDeletion([VkRHI, Dev, View, MipViews, Img, Alloc, VmaAlloc, TexSlot, UavSlots, FallbackUavSlot]() {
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
            if (Img != VK_NULL_HANDLE && VmaAlloc != VK_NULL_HANDLE)
            {
                vmaDestroyImage(VmaAlloc, Img, Alloc);
            }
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
        vkDestroyShaderModule(Device, Module, nullptr);
    }
}

FVulkanGraphicsPipelineState::~FVulkanGraphicsPipelineState()
{
    Desc.VertexShader.reset();
    Desc.PixelShader.reset();
    if (GDynamicRHI && Pipeline != VK_NULL_HANDLE)
    {
        auto* VkRHI = static_cast<FVulkanDynamicRHI*>(GDynamicRHI);
        VkDevice Dev = Device;
        VkPipeline P = Pipeline;
        VkRHI->EnqueueDeferredDeletion([Dev, P]() {
            if (Dev != VK_NULL_HANDLE && P != VK_NULL_HANDLE)
            {
                vkDestroyPipeline(Dev, P, nullptr);
            }
        });
    }
}

FVulkanComputePipelineState::~FVulkanComputePipelineState()
{
    ComputeShader.reset();
    if (GDynamicRHI && Pipeline != VK_NULL_HANDLE)
    {
        auto* VkRHI = static_cast<FVulkanDynamicRHI*>(GDynamicRHI);
        VkDevice Dev = Device;
        VkPipeline P = Pipeline;
        VkRHI->EnqueueDeferredDeletion([Dev, P]() {
            if (Dev != VK_NULL_HANDLE && P != VK_NULL_HANDLE)
            {
                vkDestroyPipeline(Dev, P, nullptr);
            }
        });
    }
}

// ============================================================================
// FVulkanViewport
// ============================================================================
FVulkanViewport::FVulkanViewport(FVulkanDynamicRHI* InRHI, void* InSDLWindow, uint32 Width, uint32 Height)
    : RHI(InRHI), SDLWindow(InSDLWindow), Size(static_cast<int32>(Width), static_cast<int32>(Height))
{
}

FVulkanViewport::~FVulkanViewport()
{
    DestroySwapchain();
    if (Surface != VK_NULL_HANDLE && RHI && RHI->Instance != VK_NULL_HANDLE)
    {
        vkDestroySurfaceKHR(RHI->Instance, Surface, nullptr);
        Surface = VK_NULL_HANDLE;
    }
}

bool FVulkanViewport::CreateSurfaceAndSwapchain(uint32 Width, uint32 Height)
{
    if (Surface == VK_NULL_HANDLE)
    {
        if (!SDL_Vulkan_CreateSurface(static_cast<SDL_Window*>(SDLWindow), RHI->Instance, &Surface))
        {
            UNICORN_LOG(LogVulkanRHI, Error, "SDL_Vulkan_CreateSurface 失败: %s", SDL_GetError());
            return false;
        }
    }

    VkSurfaceCapabilitiesKHR Caps{};
    vkGetPhysicalDeviceSurfaceCapabilitiesKHR(RHI->PhysicalDevice, Surface, &Caps);

    uint32 FormatCount = 0;
    vkGetPhysicalDeviceSurfaceFormatsKHR(RHI->PhysicalDevice, Surface, &FormatCount, nullptr);
    TArray<VkSurfaceFormatKHR> Formats(FormatCount);
    vkGetPhysicalDeviceSurfaceFormatsKHR(RHI->PhysicalDevice, Surface, &FormatCount, Formats.data());

    VkSurfaceFormatKHR Chosen = Formats[0];
    for (const auto& F : Formats)
    {
        if (F.format == VK_FORMAT_B8G8R8A8_SRGB && F.colorSpace == VK_COLOR_SPACE_SRGB_NONLINEAR_KHR)
        {
            Chosen = F;
            break;
        }
    }
    SwapchainFormat = Chosen.format;
    SwapchainPixelFormat = FVulkanDynamicRHI::FromVkFormat(SwapchainFormat);

    uint32 PresentModeCount = 0;
    vkGetPhysicalDeviceSurfacePresentModesKHR(RHI->PhysicalDevice, Surface, &PresentModeCount, nullptr);
    TArray<VkPresentModeKHR> Modes(PresentModeCount);
    vkGetPhysicalDeviceSurfacePresentModesKHR(RHI->PhysicalDevice, Surface, &PresentModeCount, Modes.data());

    VkPresentModeKHR PresentMode = VK_PRESENT_MODE_FIFO_KHR;
    for (VkPresentModeKHR M : Modes)
    {
        if (M == VK_PRESENT_MODE_MAILBOX_KHR)
        {
            PresentMode = M;
            break;
        }
    }

    VkExtent2D Extent{};
    if (Caps.currentExtent.width != UINT32_MAX)
    {
        Extent = Caps.currentExtent;
    }
    else
    {
        Extent.width = std::clamp(Width, Caps.minImageExtent.width, Caps.maxImageExtent.width);
        Extent.height = std::clamp(Height, Caps.minImageExtent.height, Caps.maxImageExtent.height);
    }
    Size = FIntPoint(static_cast<int32>(Extent.width), static_cast<int32>(Extent.height));

    uint32 ImageCount = Caps.minImageCount + 1;
    if (Caps.maxImageCount > 0 && ImageCount > Caps.maxImageCount)
    {
        ImageCount = Caps.maxImageCount;
    }

    VkSwapchainCreateInfoKHR ScInfo{};
    ScInfo.sType = VK_STRUCTURE_TYPE_SWAPCHAIN_CREATE_INFO_KHR;
    ScInfo.surface = Surface;
    ScInfo.minImageCount = ImageCount;
    ScInfo.imageFormat = Chosen.format;
    ScInfo.imageColorSpace = Chosen.colorSpace;
    ScInfo.imageExtent = Extent;
    ScInfo.imageArrayLayers = 1;
    ScInfo.imageUsage = VK_IMAGE_USAGE_COLOR_ATTACHMENT_BIT | VK_IMAGE_USAGE_TRANSFER_DST_BIT;
    ScInfo.imageSharingMode = VK_SHARING_MODE_EXCLUSIVE;
    ScInfo.preTransform = Caps.currentTransform;
    ScInfo.compositeAlpha = VK_COMPOSITE_ALPHA_OPAQUE_BIT_KHR;
    ScInfo.presentMode = PresentMode;
    ScInfo.clipped = VK_TRUE;

    if (vkCreateSwapchainKHR(RHI->Device, &ScInfo, nullptr, &Swapchain) != VK_SUCCESS)
    {
        UNICORN_LOG(LogVulkanRHI, Error, "vkCreateSwapchainKHR 失败");
        return false;
    }

    uint32 ActualCount = 0;
    vkGetSwapchainImagesKHR(RHI->Device, Swapchain, &ActualCount, nullptr);
    TArray<VkImage> Images(ActualCount);
    vkGetSwapchainImagesKHR(RHI->Device, Swapchain, &ActualCount, Images.data());

    BackBuffers.clear();
    BackBuffers.reserve(ActualCount);
    for (uint32 i = 0; i < ActualCount; ++i)
    {
        auto Tex = std::make_shared<FVulkanTexture>();
        Tex->Image = Images[i];
        Tex->bOwnsImage = false;
        Tex->bIsSwapchainImage = true;
        Tex->Desc.Width = Extent.width;
        Tex->Desc.Height = Extent.height;
        Tex->Desc.Format = SwapchainPixelFormat;
        Tex->Desc.Usage = ETextureUsageFlags::RenderTarget | ETextureUsageFlags::TransferDst;
        Tex->Desc.DebugName = "SwapchainBackBuffer_" + std::to_string(i);

        VkImageViewCreateInfo ViewInfo{};
        ViewInfo.sType = VK_STRUCTURE_TYPE_IMAGE_VIEW_CREATE_INFO;
        ViewInfo.image = Images[i];
        ViewInfo.viewType = VK_IMAGE_VIEW_TYPE_2D;
        ViewInfo.format = SwapchainFormat;
        ViewInfo.subresourceRange = { VK_IMAGE_ASPECT_COLOR_BIT, 0, 1, 0, 1 };
        check(vkCreateImageView(RHI->Device, &ViewInfo, nullptr, &Tex->ImageView) == VK_SUCCESS);

        RHI->SetObjectDebugName(reinterpret_cast<uint64>(Images[i]), VK_OBJECT_TYPE_IMAGE, Tex->Desc.DebugName);
        BackBuffers.push_back(Tex);
    }

    // Stable logical proxy returned to GT/RT/RDG; RHIThread resolves it via explicit AcquiredImageIndex
    BackBufferProxy = std::make_shared<FVulkanTexture>();
    BackBufferProxy->bOwnsImage = false;
    BackBufferProxy->bIsSwapchainImage = true;
    BackBufferProxy->Desc.Width = Extent.width;
    BackBufferProxy->Desc.Height = Extent.height;
    BackBufferProxy->Desc.Format = SwapchainPixelFormat;
    BackBufferProxy->Desc.Usage = ETextureUsageFlags::RenderTarget | ETextureUsageFlags::TransferDst;
    BackBufferProxy->Desc.DebugName = "SwapchainBackBufferProxy";

    // Create matching Reversed-Z D32_SFLOAT depth buffer
    FRHITextureDesc DepthDesc{};
    DepthDesc.Width = Extent.width;
    DepthDesc.Height = Extent.height;
    DepthDesc.Format = EPixelFormat::D32_SFLOAT;
    DepthDesc.Usage = ETextureUsageFlags::DepthStencil;
    DepthDesc.DebugName = "ViewportDepth_D32F";
    DepthTexture = std::static_pointer_cast<FVulkanTexture>(RHI->CreateTexture2D(DepthDesc));

    bNeedsResize.store(false, std::memory_order_release);
    UNICORN_LOG(LogVulkanRHI, Display, "Swapchain 已创建: %ux%u (%u 张缓冲)", Extent.width, Extent.height, ActualCount);
    return true;
}

void FVulkanViewport::DestroySwapchain()
{
    for (auto& BB : BackBuffers)
    {
        if (BB && BB->ImageView != VK_NULL_HANDLE)
        {
            vkDestroyImageView(RHI->Device, BB->ImageView, nullptr);
            BB->ImageView = VK_NULL_HANDLE;
            BB->Image = VK_NULL_HANDLE;
        }
    }
    BackBuffers.clear();
    BackBufferProxy.reset();
    DepthTexture.reset();
    RHI->FlushDeferredDeletions(true);

    if (Swapchain != VK_NULL_HANDLE)
    {
        vkDestroySwapchainKHR(RHI->Device, Swapchain, nullptr);
        Swapchain = VK_NULL_HANDLE;
    }
}

void FVulkanViewport::Resize(uint32 NewWidth, uint32 NewHeight)
{
    if (NewWidth == 0 || NewHeight == 0)
    {
        return;
    }
    RHI->FlushRHIThread();
    RHI->WaitIdle();
    DestroySwapchain();
    CreateSurfaceAndSwapchain(NewWidth, NewHeight);
}

FRHITextureRef FVulkanViewport::GetCurrentBackBuffer() const
{
    if (BackBufferProxy)
    {
        return BackBufferProxy;
    }
    if (BackBuffers.empty())
    {
        return nullptr;
    }
    return BackBuffers[CurrentImageIndex.load(std::memory_order_acquire) % BackBuffers.size()];
}

FRHITextureRef FVulkanViewport::GetBackBufferByIndex(uint32 Index) const
{
    if (BackBuffers.empty())
    {
        return nullptr;
    }
    return BackBuffers[Index % BackBuffers.size()];
}

bool FVulkanViewport::AcquireNextImage(VkSemaphore SignalSemaphore, uint32& OutImageIndex)
{
    // Use 200ms timeout so window minimize/close never hangs the RHI thread forever
    constexpr uint64 TimeoutNs = 200'000'000ULL;
    const VkResult Res = vkAcquireNextImageKHR(RHI->Device, Swapchain, TimeoutNs, SignalSemaphore, VK_NULL_HANDLE, &OutImageIndex);
    if (Res == VK_TIMEOUT || Res == VK_NOT_READY)
    {
        return false;
    }
    if (Res == VK_ERROR_OUT_OF_DATE_KHR)
    {
        bNeedsResize.store(true, std::memory_order_release);
        return false;
    }
    if (Res == VK_SUBOPTIMAL_KHR)
    {
        bNeedsResize.store(true, std::memory_order_release);
    }
    CurrentImageIndex.store(OutImageIndex, std::memory_order_release);
    return Res == VK_SUCCESS || Res == VK_SUBOPTIMAL_KHR;
}

bool FVulkanViewport::Present(VkQueue Queue, VkSemaphore WaitSemaphore, uint32 ImageIndex)
{
    VkPresentInfoKHR Info{};
    Info.sType = VK_STRUCTURE_TYPE_PRESENT_INFO_KHR;
    Info.waitSemaphoreCount = 1;
    Info.pWaitSemaphores = &WaitSemaphore;
    Info.swapchainCount = 1;
    Info.pSwapchains = &Swapchain;
    Info.pImageIndices = &ImageIndex;

    const VkResult Res = vkQueuePresentKHR(Queue, &Info);
    if (Res == VK_ERROR_OUT_OF_DATE_KHR || Res == VK_SUBOPTIMAL_KHR)
    {
        bNeedsResize.store(true, std::memory_order_release);
        return false;
    }
    return Res == VK_SUCCESS;
}

// ============================================================================
// FVulkanDynamicRHI
// ============================================================================
VkFormat FVulkanDynamicRHI::ToVkFormat(EPixelFormat Format)
{
    switch (Format)
    {
    case EPixelFormat::R8_UNORM:           return VK_FORMAT_R8_UNORM;
    case EPixelFormat::R8G8B8A8_UNORM:     return VK_FORMAT_R8G8B8A8_UNORM;
    case EPixelFormat::R8G8B8A8_SRGB:      return VK_FORMAT_R8G8B8A8_SRGB;
    case EPixelFormat::B8G8R8A8_UNORM:     return VK_FORMAT_B8G8R8A8_UNORM;
    case EPixelFormat::B8G8R8A8_SRGB:      return VK_FORMAT_B8G8R8A8_SRGB;
    case EPixelFormat::R16G16_SFLOAT:      return VK_FORMAT_R16G16_SFLOAT;
    case EPixelFormat::R16G16B16A16_UNORM: return VK_FORMAT_R16G16B16A16_UNORM;
    case EPixelFormat::R16G16B16A16_SFLOAT:return VK_FORMAT_R16G16B16A16_SFLOAT;
    case EPixelFormat::R32_SFLOAT:         return VK_FORMAT_R32_SFLOAT;
    case EPixelFormat::R32_UINT:           return VK_FORMAT_R32_UINT;
    case EPixelFormat::D32_SFLOAT:         return VK_FORMAT_D32_SFLOAT;
    case EPixelFormat::D24_UNORM_S8_UINT:  return VK_FORMAT_D24_UNORM_S8_UINT;
    default:                               return VK_FORMAT_UNDEFINED;
    }
}

EPixelFormat FVulkanDynamicRHI::FromVkFormat(VkFormat Format)
{
    switch (Format)
    {
    case VK_FORMAT_B8G8R8A8_SRGB:  return EPixelFormat::B8G8R8A8_SRGB;
    case VK_FORMAT_B8G8R8A8_UNORM: return EPixelFormat::B8G8R8A8_UNORM;
    case VK_FORMAT_R8G8B8A8_SRGB:  return EPixelFormat::R8G8B8A8_SRGB;
    case VK_FORMAT_R8G8B8A8_UNORM: return EPixelFormat::R8G8B8A8_UNORM;
    case VK_FORMAT_D32_SFLOAT:     return EPixelFormat::D32_SFLOAT;
    default:                       return EPixelFormat::Unknown;
    }
}

void FVulkanDynamicRHI::SetObjectDebugName(uint64 Handle, VkObjectType Type, const FString& Name) const
{
#if UNICORN_ENABLE_VALIDATION
    if (vkSetDebugUtilsObjectNameEXT && Device != VK_NULL_HANDLE && !Name.empty())
    {
        VkDebugUtilsObjectNameInfoEXT Info{};
        Info.sType = VK_STRUCTURE_TYPE_DEBUG_UTILS_OBJECT_NAME_INFO_EXT;
        Info.objectType = Type;
        Info.objectHandle = Handle;
        Info.pObjectName = Name.c_str();
        vkSetDebugUtilsObjectNameEXT(Device, &Info);
    }
#else
    (void)Handle; (void)Type; (void)Name;
#endif
}

bool FVulkanDynamicRHI::Initialize(void* NativeSDLWindow, uint32 Width, uint32 Height, bool bEnableRHIThread)
{
    bUseRHIThread = bEnableRHIThread;

    if (volkInitialize() != VK_SUCCESS)
    {
        UNICORN_LOG(LogVulkanRHI, Error, "volkInitialize 失败，请检查 Vulkan 驱动！");
        return false;
    }

    if (!CreateInstance(NativeSDLWindow))
    {
        return false;
    }

    // Temporary surface for physical device present-support selection
    Viewport = std::make_shared<FVulkanViewport>(this, NativeSDLWindow, Width, Height);
    if (!SDL_Vulkan_CreateSurface(static_cast<SDL_Window*>(NativeSDLWindow), Instance, &Viewport->Surface))
    {
        UNICORN_LOG(LogVulkanRHI, Error, "创建 Vulkan Surface 失败: %s", SDL_GetError());
        return false;
    }

    if (!PickPhysicalDevice(Viewport->Surface))
    {
        return false;
    }

    if (!CreateLogicalDevice())
    {
        return false;
    }

    VmaVulkanFunctions VmaFuncs{};
    VmaFuncs.vkGetInstanceProcAddr = vkGetInstanceProcAddr;
    VmaFuncs.vkGetDeviceProcAddr = vkGetDeviceProcAddr;

    VmaAllocatorCreateInfo AllocInfo{};
    AllocInfo.vulkanApiVersion = VK_API_VERSION_1_3;
    AllocInfo.physicalDevice = PhysicalDevice;
    AllocInfo.device = Device;
    AllocInfo.instance = Instance;
    AllocInfo.flags = VMA_ALLOCATOR_CREATE_BUFFER_DEVICE_ADDRESS_BIT;
    AllocInfo.pVulkanFunctions = &VmaFuncs;

    if (vmaCreateAllocator(&AllocInfo, &Allocator) != VK_SUCCESS)
    {
        UNICORN_LOG(LogVulkanRHI, Error, "vmaCreateAllocator 失败");
        return false;
    }

    if (!CreateBindlessResources() || !CreateFrameSyncObjects())
    {
        return false;
    }

    if (!Viewport->CreateSurfaceAndSwapchain(Width, Height))
    {
        return false;
    }

    GDynamicRHI = this;

    if (bUseRHIThread)
    {
        StartRHIThread();
    }

    UNICORN_LOG(LogVulkanRHI, Display,
        "Vulkan 1.3 RHI 初始化完成 | GPU: %s | DynamicRendering=%d Sync2=%d Timeline=%d Bindless=%d BDA=%d MeshShader=%d RayQuery=%d | RHIThread=%d",
        Capabilities.DeviceName.c_str(),
        Capabilities.bDynamicRendering,
        Capabilities.bSynchronization2,
        Capabilities.bTimelineSemaphore,
        Capabilities.bDescriptorIndexing,
        Capabilities.bBufferDeviceAddress,
        Capabilities.bMeshShader,
        Capabilities.bRayQuery,
        bUseRHIThread ? 1 : 0);

    return true;
}

bool FVulkanDynamicRHI::CreateInstance(void* SDLWindow)
{
    uint32 ExtCount = 0;
    if (!SDL_Vulkan_GetInstanceExtensions(static_cast<SDL_Window*>(SDLWindow), &ExtCount, nullptr))
    {
        UNICORN_LOG(LogVulkanRHI, Error, "SDL_Vulkan_GetInstanceExtensions 失败: %s", SDL_GetError());
        return false;
    }
    TArray<const char*> Extensions(ExtCount);
    SDL_Vulkan_GetInstanceExtensions(static_cast<SDL_Window*>(SDLWindow), &ExtCount, Extensions.data());

    TArray<const char*> Layers;
#if UNICORN_ENABLE_VALIDATION
    uint32 LayerCount = 0;
    vkEnumerateInstanceLayerProperties(&LayerCount, nullptr);
    TArray<VkLayerProperties> AvailableLayers(LayerCount);
    vkEnumerateInstanceLayerProperties(&LayerCount, AvailableLayers.data());
    for (const auto& L : AvailableLayers)
    {
        if (std::strcmp(L.layerName, "VK_LAYER_KHRONOS_validation") == 0)
        {
            Layers.push_back("VK_LAYER_KHRONOS_validation");
            Extensions.push_back(VK_EXT_DEBUG_UTILS_EXTENSION_NAME);
            break;
        }
    }
#endif

    VkApplicationInfo AppInfo{};
    AppInfo.sType = VK_STRUCTURE_TYPE_APPLICATION_INFO;
    AppInfo.pApplicationName = "UnicornEngine";
    AppInfo.applicationVersion = VK_MAKE_VERSION(0, 1, 0);
    AppInfo.pEngineName = "UnicornEngine";
    AppInfo.engineVersion = VK_MAKE_VERSION(0, 1, 0);
    AppInfo.apiVersion = VK_API_VERSION_1_3;

    VkDebugUtilsMessengerCreateInfoEXT DebugInfo{};
    DebugInfo.sType = VK_STRUCTURE_TYPE_DEBUG_UTILS_MESSENGER_CREATE_INFO_EXT;
    DebugInfo.messageSeverity = VK_DEBUG_UTILS_MESSAGE_SEVERITY_WARNING_BIT_EXT | VK_DEBUG_UTILS_MESSAGE_SEVERITY_ERROR_BIT_EXT;
    DebugInfo.messageType = VK_DEBUG_UTILS_MESSAGE_TYPE_GENERAL_BIT_EXT | VK_DEBUG_UTILS_MESSAGE_TYPE_VALIDATION_BIT_EXT | VK_DEBUG_UTILS_MESSAGE_TYPE_PERFORMANCE_BIT_EXT;
    DebugInfo.pfnUserCallback = DebugCallback;
    DebugInfo.pUserData = this;

    VkInstanceCreateInfo CreateInfo{};
    CreateInfo.sType = VK_STRUCTURE_TYPE_INSTANCE_CREATE_INFO;
    CreateInfo.pApplicationInfo = &AppInfo;
    CreateInfo.enabledExtensionCount = static_cast<uint32>(Extensions.size());
    CreateInfo.ppEnabledExtensionNames = Extensions.data();
    CreateInfo.enabledLayerCount = static_cast<uint32>(Layers.size());
    CreateInfo.ppEnabledLayerNames = Layers.data();
    VkValidationFeatureEnableEXT EnabledValFeatures[] = {
        VK_VALIDATION_FEATURE_ENABLE_SYNCHRONIZATION_VALIDATION_EXT
    };
    VkValidationFeaturesEXT ValFeatures{};
    ValFeatures.sType = VK_STRUCTURE_TYPE_VALIDATION_FEATURES_EXT;
    ValFeatures.enabledValidationFeatureCount = 1;
    ValFeatures.pEnabledValidationFeatures = EnabledValFeatures;
    bool bEnableSyncValidation = false;
#if UNICORN_ENABLE_VALIDATION
    if (!Layers.empty())
    {
        const char* SyncEnv = std::getenv("UNICORN_SYNC_VALIDATION");
        if (SyncEnv && std::strcmp(SyncEnv, "1") == 0)
        {
            bEnableSyncValidation = true;
            ValFeatures.pNext = &DebugInfo;
            CreateInfo.pNext = &ValFeatures;
            UNICORN_LOG(LogVulkanRHI, Display, "Vulkan Synchronization Validation 已启用 (UNICORN_SYNC_VALIDATION=1)");
        }
        else
        {
            CreateInfo.pNext = &DebugInfo;
        }
    }
#else
    (void)bEnableSyncValidation;
#endif

    if (vkCreateInstance(&CreateInfo, nullptr, &Instance) != VK_SUCCESS)
    {
        UNICORN_LOG(LogVulkanRHI, Error, "vkCreateInstance 失败");
        return false;
    }

    volkLoadInstance(Instance);

#if UNICORN_ENABLE_VALIDATION
    if (!Layers.empty() && vkCreateDebugUtilsMessengerEXT)
    {
        vkCreateDebugUtilsMessengerEXT(Instance, &DebugInfo, nullptr, &DebugMessenger);
    }
#endif
    return true;
}

bool FVulkanDynamicRHI::PickPhysicalDevice(VkSurfaceKHR TestSurface)
{
    uint32 DeviceCount = 0;
    vkEnumeratePhysicalDevices(Instance, &DeviceCount, nullptr);
    if (DeviceCount == 0)
    {
        UNICORN_LOG(LogVulkanRHI, Error, "未检测到支持 Vulkan 的 GPU 设备");
        return false;
    }
    TArray<VkPhysicalDevice> Devices(DeviceCount);
    vkEnumeratePhysicalDevices(Instance, &DeviceCount, Devices.data());

    int BestScore = -1;
    for (VkPhysicalDevice Dev : Devices)
    {
        VkPhysicalDeviceProperties Props{};
        vkGetPhysicalDeviceProperties(Dev, &Props);
        if (Props.apiVersion < VK_API_VERSION_1_3)
        {
            continue;
        }

        uint32 QueueCount = 0;
        vkGetPhysicalDeviceQueueFamilyProperties(Dev, &QueueCount, nullptr);
        TArray<VkQueueFamilyProperties> Queues(QueueCount);
        vkGetPhysicalDeviceQueueFamilyProperties(Dev, &QueueCount, Queues.data());

        int32 FoundFamily = -1;
        for (uint32 i = 0; i < QueueCount; ++i)
        {
            VkBool32 bPresent = VK_FALSE;
            vkGetPhysicalDeviceSurfaceSupportKHR(Dev, i, TestSurface, &bPresent);
            if ((Queues[i].queueFlags & VK_QUEUE_GRAPHICS_BIT) && bPresent)
            {
                FoundFamily = static_cast<int32>(i);
                break;
            }
        }
        if (FoundFamily < 0)
        {
            continue;
        }

        int Score = 100;
        if (Props.deviceType == VK_PHYSICAL_DEVICE_TYPE_DISCRETE_GPU)
        {
            Score += 1000;
        }
        if (Score > BestScore)
        {
            BestScore = Score;
            PhysicalDevice = Dev;
            GraphicsQueueFamily = static_cast<uint32>(FoundFamily);
            Capabilities.DeviceName = Props.deviceName;
            Capabilities.ApiVersionMajor = VK_API_VERSION_MAJOR(Props.apiVersion);
            Capabilities.ApiVersionMinor = VK_API_VERSION_MINOR(Props.apiVersion);
            TimestampPeriodNs = Props.limits.timestampPeriod;
        }
    }

    if (PhysicalDevice == VK_NULL_HANDLE)
    {
        UNICORN_LOG(LogVulkanRHI, Error, "未找到满足 Vulkan 1.3 基线的 GPU 设备");
        return false;
    }

    // Probe optional extensions (Mesh Shader / Ray Query)
    uint32 ExtCount = 0;
    vkEnumerateDeviceExtensionProperties(PhysicalDevice, nullptr, &ExtCount, nullptr);
    TArray<VkExtensionProperties> Exts(ExtCount);
    vkEnumerateDeviceExtensionProperties(PhysicalDevice, nullptr, &ExtCount, Exts.data());
    for (const auto& E : Exts)
    {
        if (std::strcmp(E.extensionName, VK_EXT_MESH_SHADER_EXTENSION_NAME) == 0) Capabilities.bMeshShader = true;
        if (std::strcmp(E.extensionName, VK_KHR_RAY_QUERY_EXTENSION_NAME) == 0)   Capabilities.bRayQuery = true;
    }
    return true;
}

bool FVulkanDynamicRHI::CreateLogicalDevice()
{
    float Priority = 1.0f;
    VkDeviceQueueCreateInfo QueueInfo{};
    QueueInfo.sType = VK_STRUCTURE_TYPE_DEVICE_QUEUE_CREATE_INFO;
    QueueInfo.queueFamilyIndex = GraphicsQueueFamily;
    QueueInfo.queueCount = 1;
    QueueInfo.pQueuePriorities = &Priority;

    VkPhysicalDeviceVulkan13Features Feat13{};
    Feat13.sType = VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_VULKAN_1_3_FEATURES;
    Feat13.dynamicRendering = VK_TRUE;
    Feat13.synchronization2 = VK_TRUE;
    Feat13.shaderDemoteToHelperInvocation = VK_TRUE;

    VkPhysicalDeviceVulkan12Features Feat12{};
    Feat12.sType = VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_VULKAN_1_2_FEATURES;
    Feat12.pNext = &Feat13;
    Feat12.timelineSemaphore = VK_TRUE;
    Feat12.descriptorIndexing = VK_TRUE;
    Feat12.descriptorBindingSampledImageUpdateAfterBind = VK_TRUE;
    Feat12.descriptorBindingStorageImageUpdateAfterBind = VK_TRUE;
    Feat12.descriptorBindingStorageBufferUpdateAfterBind = VK_TRUE;
    Feat12.descriptorBindingPartiallyBound = VK_TRUE;
    Feat12.runtimeDescriptorArray = VK_TRUE;
    Feat12.shaderSampledImageArrayNonUniformIndexing = VK_TRUE;
    Feat12.shaderStorageImageArrayNonUniformIndexing = VK_TRUE;
    Feat12.shaderStorageBufferArrayNonUniformIndexing = VK_TRUE;
    Feat12.drawIndirectCount = VK_TRUE;
    Feat12.bufferDeviceAddress = VK_TRUE;
    Feat12.scalarBlockLayout = VK_TRUE;

    VkPhysicalDeviceFeatures2 Feat2{};
    Feat2.sType = VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_FEATURES_2;
    Feat2.pNext = &Feat12;
    Feat2.features.samplerAnisotropy = VK_TRUE;
    Feat2.features.multiDrawIndirect = VK_TRUE;
    Feat2.features.drawIndirectFirstInstance = VK_TRUE;
    Feat2.features.geometryShader = VK_TRUE;
    Feat2.features.fragmentStoresAndAtomics = VK_TRUE;

    TArray<const char*> DeviceExtensions = { VK_KHR_SWAPCHAIN_EXTENSION_NAME };

    VkDeviceCreateInfo DevInfo{};
    DevInfo.sType = VK_STRUCTURE_TYPE_DEVICE_CREATE_INFO;
    DevInfo.pNext = &Feat2;
    DevInfo.queueCreateInfoCount = 1;
    DevInfo.pQueueCreateInfos = &QueueInfo;
    DevInfo.enabledExtensionCount = static_cast<uint32>(DeviceExtensions.size());
    DevInfo.ppEnabledExtensionNames = DeviceExtensions.data();

    if (vkCreateDevice(PhysicalDevice, &DevInfo, nullptr, &Device) != VK_SUCCESS)
    {
        UNICORN_LOG(LogVulkanRHI, Error, "vkCreateDevice 失败（请确认显卡驱动支持 Vulkan 1.3 DynamicRendering/Sync2/Bindless/BDA）");
        return false;
    }

    volkLoadDevice(Device);
    vkGetDeviceQueue(Device, GraphicsQueueFamily, 0, &GraphicsQueue);

    Capabilities.bDynamicRendering = true;
    Capabilities.bSynchronization2 = true;
    Capabilities.bTimelineSemaphore = true;
    Capabilities.bDescriptorIndexing = true;
    Capabilities.bBufferDeviceAddress = true;
    return true;
}

bool FVulkanDynamicRHI::CreateBindlessResources()
{
    VkDescriptorSetLayoutBinding Bindings[4]{};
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

    const VkDescriptorBindingFlags CommonFlags =
        VK_DESCRIPTOR_BINDING_PARTIALLY_BOUND_BIT | VK_DESCRIPTOR_BINDING_UPDATE_AFTER_BIND_BIT;
    VkDescriptorBindingFlags Flags[4] = { CommonFlags, CommonFlags, CommonFlags, CommonFlags };

    VkDescriptorSetLayoutBindingFlagsCreateInfo FlagsInfo{};
    FlagsInfo.sType = VK_STRUCTURE_TYPE_DESCRIPTOR_SET_LAYOUT_BINDING_FLAGS_CREATE_INFO;
    FlagsInfo.bindingCount = 4;
    FlagsInfo.pBindingFlags = Flags;

    VkDescriptorSetLayoutCreateInfo LayoutInfo{};
    LayoutInfo.sType = VK_STRUCTURE_TYPE_DESCRIPTOR_SET_LAYOUT_CREATE_INFO;
    LayoutInfo.pNext = &FlagsInfo;
    LayoutInfo.flags = VK_DESCRIPTOR_SET_LAYOUT_CREATE_UPDATE_AFTER_BIND_POOL_BIT;
    LayoutInfo.bindingCount = 4;
    LayoutInfo.pBindings = Bindings;
    if (vkCreateDescriptorSetLayout(Device, &LayoutInfo, nullptr, &BindlessSetLayout) != VK_SUCCESS)
    {
        return false;
    }

    VkDescriptorPoolSize PoolSizes[4] = {
        { VK_DESCRIPTOR_TYPE_SAMPLED_IMAGE,  GMaxBindlessTextures },
        { VK_DESCRIPTOR_TYPE_SAMPLER,        GMaxBindlessSamplers },
        { VK_DESCRIPTOR_TYPE_STORAGE_IMAGE,  GMaxBindlessStorageImages },
        { VK_DESCRIPTOR_TYPE_STORAGE_BUFFER, GMaxBindlessStorageBuffers }
    };

    VkDescriptorPoolCreateInfo PoolInfo{};
    PoolInfo.sType = VK_STRUCTURE_TYPE_DESCRIPTOR_POOL_CREATE_INFO;
    PoolInfo.flags = VK_DESCRIPTOR_POOL_CREATE_UPDATE_AFTER_BIND_BIT;
    PoolInfo.maxSets = 1;
    PoolInfo.poolSizeCount = 4;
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

bool FVulkanDynamicRHI::CreateFrameSyncObjects()
{
    VkSemaphoreTypeCreateInfo TimelineType{};
    TimelineType.sType = VK_STRUCTURE_TYPE_SEMAPHORE_TYPE_CREATE_INFO;
    TimelineType.semaphoreType = VK_SEMAPHORE_TYPE_TIMELINE;
    TimelineType.initialValue = 0;

    VkSemaphoreCreateInfo SemInfo{};
    SemInfo.sType = VK_STRUCTURE_TYPE_SEMAPHORE_CREATE_INFO;
    SemInfo.pNext = &TimelineType;
    if (vkCreateSemaphore(Device, &SemInfo, nullptr, &TimelineSemaphore) != VK_SUCCESS)
    {
        return false;
    }

    VkCommandPoolCreateInfo PoolInfo{};
    PoolInfo.sType = VK_STRUCTURE_TYPE_COMMAND_POOL_CREATE_INFO;
    PoolInfo.flags = VK_COMMAND_POOL_CREATE_RESET_COMMAND_BUFFER_BIT;
    PoolInfo.queueFamilyIndex = GraphicsQueueFamily;

    if (vkCreateCommandPool(Device, &PoolInfo, nullptr, &UploadCommandPool) != VK_SUCCESS)
    {
        return false;
    }

    VkSemaphoreCreateInfo BinSemInfo{};
    BinSemInfo.sType = VK_STRUCTURE_TYPE_SEMAPHORE_CREATE_INFO;

    for (uint32 i = 0; i < GMaxFramesInFlight; ++i)
    {
        auto& Sync = FrameSyncs[i];
        if (vkCreateCommandPool(Device, &PoolInfo, nullptr, &Sync.CommandPool) != VK_SUCCESS)
        {
            return false;
        }
        VkCommandBufferAllocateInfo CmdInfo{};
        CmdInfo.sType = VK_STRUCTURE_TYPE_COMMAND_BUFFER_ALLOCATE_INFO;
        CmdInfo.commandPool = Sync.CommandPool;
        CmdInfo.level = VK_COMMAND_BUFFER_LEVEL_PRIMARY;
        CmdInfo.commandBufferCount = 1;
        if (vkAllocateCommandBuffers(Device, &CmdInfo, &Sync.CommandBuffer) != VK_SUCCESS)
        {
            return false;
        }
        if (vkCreateSemaphore(Device, &BinSemInfo, nullptr, &Sync.ImageAvailableSemaphore) != VK_SUCCESS ||
            vkCreateSemaphore(Device, &BinSemInfo, nullptr, &Sync.RenderFinishedSemaphore) != VK_SUCCESS)
        {
            return false;
        }
        VkQueryPoolCreateInfo QpInfo{};
        QpInfo.sType = VK_STRUCTURE_TYPE_QUERY_POOL_CREATE_INFO;
        QpInfo.queryType = VK_QUERY_TYPE_TIMESTAMP;
        QpInfo.queryCount = GMaxTimestampQueriesPerFrame;
        if (vkCreateQueryPool(Device, &QpInfo, nullptr, &Sync.TimestampQueryPool) != VK_SUCCESS)
        {
            return false;
        }
    }
    return true;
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

void FVulkanDynamicRHI::ImmediateSubmit(const std::function<void(VkCommandBuffer)>& RecordFn)
{
    std::lock_guard Lock(UploadMutex);
    VkCommandBufferAllocateInfo AllocInfo{};
    AllocInfo.sType = VK_STRUCTURE_TYPE_COMMAND_BUFFER_ALLOCATE_INFO;
    AllocInfo.commandPool = UploadCommandPool;
    AllocInfo.level = VK_COMMAND_BUFFER_LEVEL_PRIMARY;
    AllocInfo.commandBufferCount = 1;

    VkCommandBuffer Cmd = VK_NULL_HANDLE;
    check(vkAllocateCommandBuffers(Device, &AllocInfo, &Cmd) == VK_SUCCESS);

    VkCommandBufferBeginInfo BeginInfo{};
    BeginInfo.sType = VK_STRUCTURE_TYPE_COMMAND_BUFFER_BEGIN_INFO;
    BeginInfo.flags = VK_COMMAND_BUFFER_USAGE_ONE_TIME_SUBMIT_BIT;
    vkBeginCommandBuffer(Cmd, &BeginInfo);

    RecordFn(Cmd);

    vkEndCommandBuffer(Cmd);

    VkCommandBufferSubmitInfo CmdSub{};
    CmdSub.sType = VK_STRUCTURE_TYPE_COMMAND_BUFFER_SUBMIT_INFO;
    CmdSub.commandBuffer = Cmd;

    VkSubmitInfo2 SubInfo{};
    SubInfo.sType = VK_STRUCTURE_TYPE_SUBMIT_INFO_2;
    SubInfo.commandBufferInfoCount = 1;
    SubInfo.pCommandBufferInfos = &CmdSub;

    VkFence Fence = VK_NULL_HANDLE;
    VkFenceCreateInfo FenceInfo{};
    FenceInfo.sType = VK_STRUCTURE_TYPE_FENCE_CREATE_INFO;
    vkCreateFence(Device, &FenceInfo, nullptr, &Fence);

    VkResult SubmitRes = VK_SUCCESS;
    {
        std::lock_guard QueueLock(GraphicsQueueMutex);
        SubmitRes = vkQueueSubmit2(GraphicsQueue, 1, &SubInfo, Fence);
    }
    if (SubmitRes != VK_SUCCESS)
    {
        UNICORN_LOG(LogVulkanRHI, Error, "ImmediateSubmit vkQueueSubmit2 失败: VkResult=%d", static_cast<int>(SubmitRes));
    }
    check(SubmitRes == VK_SUCCESS);
    vkWaitForFences(Device, 1, &Fence, VK_TRUE, UINT64_MAX);

    vkDestroyFence(Device, Fence, nullptr);
    vkFreeCommandBuffers(Device, UploadCommandPool, 1, &Cmd);
}

FRHIBufferRef FVulkanDynamicRHI::CreateBuffer(const FRHIBufferDesc& Desc, const void* InitialData)
{
    VkBufferUsageFlags Usage = 0;
    if (EnumHasAnyFlags(Desc.Usage, EBufferUsageFlags::VertexBuffer))        Usage |= VK_BUFFER_USAGE_VERTEX_BUFFER_BIT;
    if (EnumHasAnyFlags(Desc.Usage, EBufferUsageFlags::IndexBuffer))         Usage |= VK_BUFFER_USAGE_INDEX_BUFFER_BIT;
    if (EnumHasAnyFlags(Desc.Usage, EBufferUsageFlags::UniformBuffer))       Usage |= VK_BUFFER_USAGE_UNIFORM_BUFFER_BIT;
    if (EnumHasAnyFlags(Desc.Usage, EBufferUsageFlags::StorageBuffer))       Usage |= VK_BUFFER_USAGE_STORAGE_BUFFER_BIT;
    if (EnumHasAnyFlags(Desc.Usage, EBufferUsageFlags::IndirectBuffer))      Usage |= VK_BUFFER_USAGE_INDIRECT_BUFFER_BIT | VK_BUFFER_USAGE_TRANSFER_DST_BIT;
    if (EnumHasAnyFlags(Desc.Usage, EBufferUsageFlags::TransferSrc))         Usage |= VK_BUFFER_USAGE_TRANSFER_SRC_BIT;
    if (EnumHasAnyFlags(Desc.Usage, EBufferUsageFlags::TransferDst))         Usage |= VK_BUFFER_USAGE_TRANSFER_DST_BIT;
    if (EnumHasAnyFlags(Desc.Usage, EBufferUsageFlags::ShaderDeviceAddress)) Usage |= VK_BUFFER_USAGE_SHADER_DEVICE_ADDRESS_BIT;
    if (EnumHasAnyFlags(Desc.Usage, EBufferUsageFlags::StorageBuffer))       Usage |= VK_BUFFER_USAGE_TRANSFER_DST_BIT;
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
        VmaInfo.flags = VMA_ALLOCATION_CREATE_HOST_ACCESS_SEQUENTIAL_WRITE_BIT | VMA_ALLOCATION_CREATE_MAPPED_BIT;
    }

    auto Out = std::make_shared<FVulkanBuffer>();
    Out->Allocator = Allocator;
    Out->SizeBytes = Desc.SizeBytes;
    Out->DebugName = Desc.DebugName;

    VmaAllocationInfo ResultInfo{};
    check(vmaCreateBuffer(Allocator, &BufInfo, &VmaInfo, &Out->Buffer, &Out->Allocation, &ResultInfo) == VK_SUCCESS);
    Out->MappedPtr = ResultInfo.pMappedData;

    if (EnumHasAnyFlags(Desc.Usage, EBufferUsageFlags::ShaderDeviceAddress))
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
    const bool bDepth = IsDepthFormat(Desc.Format);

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

    check(vmaCreateImage(Allocator, &ImgInfo, &VmaInfo, &Out->Image, &Out->Allocation, nullptr) == VK_SUCCESS);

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
        ToSrc.srcStageMask = VK_PIPELINE_STAGE_2_ALL_COMMANDS_BIT;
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
        Restore.dstStageMask = VK_PIPELINE_STAGE_2_ALL_COMMANDS_BIT;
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
    SetObjectDebugName(reinterpret_cast<uint64>(Out->Module), VK_OBJECT_TYPE_SHADER_MODULE, Out->DebugName);
    return Out;
}

FRHIGraphicsPipelineStateRef FVulkanDynamicRHI::CreateGraphicsPipelineState(const FRHIGraphicsPipelineDesc& Desc)
{
    auto VS = std::static_pointer_cast<FVulkanShader>(Desc.VertexShader);
    auto PS = std::static_pointer_cast<FVulkanShader>(Desc.PixelShader);
    check(VS && PS);

    VkPipelineShaderStageCreateInfo Stages[2]{};
    Stages[0].sType = VK_STRUCTURE_TYPE_PIPELINE_SHADER_STAGE_CREATE_INFO;
    Stages[0].stage = VK_SHADER_STAGE_VERTEX_BIT;
    Stages[0].module = VS->Module;
    Stages[0].pName = VS->EntryPoint.c_str();

    Stages[1].sType = VK_STRUCTURE_TYPE_PIPELINE_SHADER_STAGE_CREATE_INFO;
    Stages[1].stage = VK_SHADER_STAGE_FRAGMENT_BIT;
    Stages[1].module = PS->Module;
    Stages[1].pName = PS->EntryPoint.c_str();

    VkVertexInputBindingDescription Binding{};
    Binding.binding = 0;
    Binding.stride = Desc.VertexLayout.Stride;
    Binding.inputRate = VK_VERTEX_INPUT_RATE_VERTEX;

    TArray<VkVertexInputAttributeDescription> Attrs;
    Attrs.reserve(Desc.VertexLayout.Elements.size());
    for (const auto& El : Desc.VertexLayout.Elements)
    {
        VkVertexInputAttributeDescription A{};
        A.location = El.Location;
        A.binding = 0;
        A.offset = El.Offset;
        switch (El.Type)
        {
        case EVertexElementType::Float2: A.format = VK_FORMAT_R32G32_SFLOAT; break;
        case EVertexElementType::Float3: A.format = VK_FORMAT_R32G32B32_SFLOAT; break;
        case EVertexElementType::Float4: A.format = VK_FORMAT_R32G32B32A32_SFLOAT; break;
        }
        Attrs.push_back(A);
    }

    VkPipelineVertexInputStateCreateInfo VI{};
    VI.sType = VK_STRUCTURE_TYPE_PIPELINE_VERTEX_INPUT_STATE_CREATE_INFO;
    VI.vertexBindingDescriptionCount = Desc.VertexLayout.Stride > 0 ? 1u : 0u;
    VI.pVertexBindingDescriptions = Desc.VertexLayout.Stride > 0 ? &Binding : nullptr;
    VI.vertexAttributeDescriptionCount = static_cast<uint32>(Attrs.size());
    VI.pVertexAttributeDescriptions = Attrs.data();

    VkPipelineInputAssemblyStateCreateInfo IA{};
    IA.sType = VK_STRUCTURE_TYPE_PIPELINE_INPUT_ASSEMBLY_STATE_CREATE_INFO;
    IA.topology = VK_PRIMITIVE_TOPOLOGY_TRIANGLE_LIST;

    VkPipelineViewportStateCreateInfo VP{};
    VP.sType = VK_STRUCTURE_TYPE_PIPELINE_VIEWPORT_STATE_CREATE_INFO;
    VP.viewportCount = 1;
    VP.scissorCount = 1;

    VkPipelineRasterizationStateCreateInfo RS{};
    RS.sType = VK_STRUCTURE_TYPE_PIPELINE_RASTERIZATION_STATE_CREATE_INFO;
    RS.polygonMode = VK_POLYGON_MODE_FILL;
    RS.lineWidth = 1.0f;
    RS.cullMode = Desc.CullMode == ECullMode::None ? VK_CULL_MODE_NONE :
                  (Desc.CullMode == ECullMode::Front ? VK_CULL_MODE_FRONT_BIT : VK_CULL_MODE_BACK_BIT);
    RS.frontFace = Desc.bFrontCounterClockwise ? VK_FRONT_FACE_COUNTER_CLOCKWISE : VK_FRONT_FACE_CLOCKWISE;

    VkPipelineMultisampleStateCreateInfo MS{};
    MS.sType = VK_STRUCTURE_TYPE_PIPELINE_MULTISAMPLE_STATE_CREATE_INFO;
    MS.rasterizationSamples = VK_SAMPLE_COUNT_1_BIT;

    VkPipelineDepthStencilStateCreateInfo DS{};
    DS.sType = VK_STRUCTURE_TYPE_PIPELINE_DEPTH_STENCIL_STATE_CREATE_INFO;
    DS.depthTestEnable = Desc.bDepthTestEnable ? VK_TRUE : VK_FALSE;
    DS.depthWriteEnable = Desc.bDepthWriteEnable ? VK_TRUE : VK_FALSE;
    DS.depthCompareOp = ToVkCompareOp(Desc.DepthCompareOp);

    TArray<VkPipelineColorBlendAttachmentState> BlendAtts(Desc.ColorAttachmentFormats.size());
    for (auto& B : BlendAtts)
    {
        B.colorWriteMask = VK_COLOR_COMPONENT_R_BIT | VK_COLOR_COMPONENT_G_BIT | VK_COLOR_COMPONENT_B_BIT | VK_COLOR_COMPONENT_A_BIT;
        if (Desc.bAdditiveBlend)
        {
            B.blendEnable = VK_TRUE;
            B.srcColorBlendFactor = VK_BLEND_FACTOR_ONE;
            B.dstColorBlendFactor = VK_BLEND_FACTOR_ONE;
            B.colorBlendOp = VK_BLEND_OP_ADD;
            B.srcAlphaBlendFactor = VK_BLEND_FACTOR_ONE;
            B.dstAlphaBlendFactor = VK_BLEND_FACTOR_ONE;
            B.alphaBlendOp = VK_BLEND_OP_ADD;
        }
        else if (Desc.bAlphaBlend)
        {
            B.blendEnable = VK_TRUE;
            B.srcColorBlendFactor = VK_BLEND_FACTOR_SRC_ALPHA;
            B.dstColorBlendFactor = VK_BLEND_FACTOR_ONE_MINUS_SRC_ALPHA;
            B.colorBlendOp = VK_BLEND_OP_ADD;
            B.srcAlphaBlendFactor = VK_BLEND_FACTOR_ONE;
            B.dstAlphaBlendFactor = VK_BLEND_FACTOR_ONE_MINUS_SRC_ALPHA;
            B.alphaBlendOp = VK_BLEND_OP_ADD;
        }
    }

    VkPipelineColorBlendStateCreateInfo CB{};
    CB.sType = VK_STRUCTURE_TYPE_PIPELINE_COLOR_BLEND_STATE_CREATE_INFO;
    CB.attachmentCount = static_cast<uint32>(BlendAtts.size());
    CB.pAttachments = BlendAtts.data();

    VkDynamicState DynStates[2] = { VK_DYNAMIC_STATE_VIEWPORT, VK_DYNAMIC_STATE_SCISSOR };
    VkPipelineDynamicStateCreateInfo Dyn{};
    Dyn.sType = VK_STRUCTURE_TYPE_PIPELINE_DYNAMIC_STATE_CREATE_INFO;
    Dyn.dynamicStateCount = 2;
    Dyn.pDynamicStates = DynStates;

    TArray<VkFormat> ColorFormats;
    for (EPixelFormat F : Desc.ColorAttachmentFormats)
    {
        ColorFormats.push_back(ToVkFormat(F));
    }

    VkPipelineRenderingCreateInfo RenderingInfo{};
    RenderingInfo.sType = VK_STRUCTURE_TYPE_PIPELINE_RENDERING_CREATE_INFO;
    RenderingInfo.colorAttachmentCount = static_cast<uint32>(ColorFormats.size());
    RenderingInfo.pColorAttachmentFormats = ColorFormats.data();
    RenderingInfo.depthAttachmentFormat = (Desc.DepthAttachmentFormat != EPixelFormat::Unknown)
        ? ToVkFormat(Desc.DepthAttachmentFormat) : VK_FORMAT_UNDEFINED;

    VkGraphicsPipelineCreateInfo PipeInfo{};
    PipeInfo.sType = VK_STRUCTURE_TYPE_GRAPHICS_PIPELINE_CREATE_INFO;
    PipeInfo.pNext = &RenderingInfo;
    PipeInfo.stageCount = 2;
    PipeInfo.pStages = Stages;
    PipeInfo.pVertexInputState = &VI;
    PipeInfo.pInputAssemblyState = &IA;
    PipeInfo.pViewportState = &VP;
    PipeInfo.pRasterizationState = &RS;
    PipeInfo.pMultisampleState = &MS;
    PipeInfo.pDepthStencilState = &DS;
    PipeInfo.pColorBlendState = &CB;
    PipeInfo.pDynamicState = &Dyn;
    PipeInfo.layout = SharedPipelineLayout;

    auto Out = std::make_shared<FVulkanGraphicsPipelineState>();
    Out->Device = Device;
    Out->Desc = Desc;
    if (vkCreateGraphicsPipelines(Device, VK_NULL_HANDLE, 1, &PipeInfo, nullptr, &Out->Pipeline) != VK_SUCCESS)
    {
        UNICORN_LOG(LogVulkanRHI, Error, "vkCreateGraphicsPipelines 失败: %s", Desc.DebugName.c_str());
        return nullptr;
    }
    SetObjectDebugName(reinterpret_cast<uint64>(Out->Pipeline), VK_OBJECT_TYPE_PIPELINE, Desc.DebugName);
    return Out;
}

void FVulkanDynamicRHI::EnqueueDeferredDeletion(std::function<void()> DestroyFunc)
{
    std::lock_guard Lock(DeletionMutex);
    DeletionQueue.push_back({ NextTimelineValue.load(std::memory_order_acquire), std::move(DestroyFunc) });
}

void FVulkanDynamicRHI::FlushDeferredDeletions(bool bForceAll)
{
    uint64 CompletedValue = 0;
    if (!bForceAll && TimelineSemaphore != VK_NULL_HANDLE)
    {
        vkGetSemaphoreCounterValue(Device, TimelineSemaphore, &CompletedValue);
    }

    TArray<FDeferredDeletionEntry> ToDestroy;
    {
        std::lock_guard Lock(DeletionMutex);
        auto It = DeletionQueue.begin();
        while (It != DeletionQueue.end())
        {
            if (bForceAll || It->TimelineValue <= CompletedValue)
            {
                ToDestroy.push_back(std::move(*It));
                It = DeletionQueue.erase(It);
            }
            else
            {
                ++It;
            }
        }
    }

    for (auto& E : ToDestroy)
    {
        if (E.DestroyFunc)
        {
            E.DestroyFunc();
        }
    }
}

FRHIComputePipelineStateRef FVulkanDynamicRHI::CreateComputePipelineState(const FRHIShaderRef& ComputeShader, FStringView DebugName)
{
    auto CS = std::static_pointer_cast<FVulkanShader>(ComputeShader);
    check(CS);

    VkPipelineShaderStageCreateInfo Stage{};
    Stage.sType = VK_STRUCTURE_TYPE_PIPELINE_SHADER_STAGE_CREATE_INFO;
    Stage.stage = VK_SHADER_STAGE_COMPUTE_BIT;
    Stage.module = CS->Module;
    Stage.pName = CS->EntryPoint.c_str();

    VkComputePipelineCreateInfo PipeInfo{};
    PipeInfo.sType = VK_STRUCTURE_TYPE_COMPUTE_PIPELINE_CREATE_INFO;
    PipeInfo.stage = Stage;
    PipeInfo.layout = SharedPipelineLayout;

    auto Out = std::make_shared<FVulkanComputePipelineState>();
    Out->Device = Device;
    Out->ComputeShader = ComputeShader;
    Out->DebugName = FString(DebugName);
    if (vkCreateComputePipelines(Device, VK_NULL_HANDLE, 1, &PipeInfo, nullptr, &Out->Pipeline) != VK_SUCCESS)
    {
        UNICORN_LOG(LogVulkanRHI, Error, "vkCreateComputePipelines 失败: %s", Out->DebugName.c_str());
        return nullptr;
    }
    SetObjectDebugName(reinterpret_cast<uint64>(Out->Pipeline), VK_OBJECT_TYPE_PIPELINE, Out->DebugName);
    return Out;
}

void FVulkanDynamicRHI::BeginFrame_RHI(uint64 /*FrameNumber*/)
{
    FlushDeferredDeletions(false);
}

void FVulkanDynamicRHI::StartRHIThread()
{
    bStoppingRHI.store(false, std::memory_order_release);
    RHIThread = std::thread([this]() { RHIThreadLoop(); });
}

void FVulkanDynamicRHI::StopRHIThread()
{
    if (!RHIThread.joinable())
    {
        return;
    }
    {
        std::lock_guard Lock(JobMutex);
        bStoppingRHI.store(true, std::memory_order_release);
    }
    JobCv.notify_all();
    FlushCv.notify_all();
    RHIThread.join();
}

void FVulkanDynamicRHI::RHIThreadLoop()
{
    SetCurrentThreadName("RHIThread");
    const uint32 IdHash = static_cast<uint32>(std::hash<std::thread::id>{}(std::this_thread::get_id()));
    RHIThreadIdHash.store(IdHash, std::memory_order_release);
    UNICORN_LOG(LogVulkanRHI, Display, "RHIThread 已启动 (ThreadIdHash=%u)", IdHash);

    while (true)
    {
        FRHIJob Job;
        {
            std::unique_lock Lock(JobMutex);
            JobCv.wait(Lock, [this]() {
                return bStoppingRHI.load(std::memory_order_acquire) || !JobQueue.empty();
            });
            if (bStoppingRHI.load(std::memory_order_acquire) && JobQueue.empty())
            {
                break;
            }
            Job = std::move(JobQueue.front());
            JobQueue.pop();
        }

        ExecuteJob_RHIThread(Job);

        {
            std::lock_guard Lock(JobMutex);
            InFlightJobs.fetch_sub(1, std::memory_order_acq_rel);
        }
        FlushCv.notify_all();
    }
    UNICORN_LOG(LogVulkanRHI, Display, "RHIThread 已安全退出");
}

void FVulkanDynamicRHI::SubmitCommandPacket(TUniquePtr<FRHICommandPacket> Packet, bool bPresent)
{
    if (!Packet)
    {
        return;
    }
    const uint64 FrameNum = Packet->FrameNumber;
    FRHIJob Job{ std::move(Packet), bPresent, FrameNum };

    if (bUseRHIThread)
    {
        // Backpressure: cap in-flight jobs queued for RHIThread to GMaxFramesInFlight
        // so RenderThread cannot run thousands of frames ahead of Swapchain Present.
        {
            std::unique_lock Lock(JobMutex);
            FlushCv.wait(Lock, [this]() {
                return InFlightJobs.load(std::memory_order_acquire) < GMaxFramesInFlight ||
                       bStoppingRHI.load(std::memory_order_acquire);
            });
            if (bStoppingRHI.load(std::memory_order_acquire))
            {
                return;
            }
            InFlightJobs.fetch_add(1, std::memory_order_acq_rel);
            JobQueue.push(std::move(Job));
        }
        JobCv.notify_one();
    }
    else
    {
        const uint32 IdHash = static_cast<uint32>(std::hash<std::thread::id>{}(std::this_thread::get_id()));
        RHIThreadIdHash.store(IdHash, std::memory_order_release);
        ExecuteJob_RHIThread(Job);
    }
}

void FVulkanDynamicRHI::FlushRHIThread()
{
    if (!bUseRHIThread)
    {
        return;
    }
    std::unique_lock Lock(JobMutex);
    FlushCv.wait(Lock, [this]() {
        return InFlightJobs.load(std::memory_order_acquire) == 0 && JobQueue.empty();
    });
}

void FVulkanDynamicRHI::ExecuteJob_RHIThread(FRHIJob& Job)
{
    if (!Viewport || Viewport->Swapchain == VK_NULL_HANDLE)
    {
        return;
    }

    const uint32 Slot = static_cast<uint32>(Job.FrameNumber % GMaxFramesInFlight);
    auto& Sync = FrameSyncs[Slot];

    // Wait for GPU to finish previous use of this frame slot
    if (Sync.SubmittedTimelineValue > 0)
    {
        VkSemaphoreWaitInfo WaitInfo{};
        WaitInfo.sType = VK_STRUCTURE_TYPE_SEMAPHORE_WAIT_INFO;
        WaitInfo.semaphoreCount = 1;
        WaitInfo.pSemaphores = &TimelineSemaphore;
        WaitInfo.pValues = &Sync.SubmittedTimelineValue;
        vkWaitSemaphores(Device, &WaitInfo, UINT64_MAX);

        // Harvest completed GPU timestamps for this slot
        if (Sync.TimestampQueryPool != VK_NULL_HANDLE && !Sync.PendingTimestamps.empty())
        {
            uint64 Results[GMaxTimestampQueriesPerFrame]{};
            const uint32 Count = Sync.NextQueryIndex;
            if (Count > 0 && vkGetQueryPoolResults(Device, Sync.TimestampQueryPool, 0, Count,
                Count * sizeof(uint64), Results, sizeof(uint64), VK_QUERY_RESULT_64_BIT) == VK_SUCCESS)
            {
                std::lock_guard Lock(TimestampMutex);
                for (const auto& Rec : Sync.PendingTimestamps)
                {
                    if (Rec.EndQuery > Rec.StartQuery && Rec.EndQuery < Count)
                    {
                        const double DeltaNs = static_cast<double>(Results[Rec.EndQuery] - Results[Rec.StartQuery]) * TimestampPeriodNs;
                        PassGpuTimesMs[Rec.PassName] = static_cast<float>(DeltaNs * 1e-6);
                    }
                }
            }
            Sync.PendingTimestamps.clear();
            Sync.NextQueryIndex = 0;
        }
    }

    FlushDeferredDeletions(false);

    uint32 ImageIndex = 0;
    if (Job.bPresent)
    {
        if (!Viewport->AcquireNextImage(Sync.ImageAvailableSemaphore, ImageIndex))
        {
            return;
        }
    }

    vkResetCommandPool(Device, Sync.CommandPool, 0);

    VkCommandBufferBeginInfo BeginInfo{};
    BeginInfo.sType = VK_STRUCTURE_TYPE_COMMAND_BUFFER_BEGIN_INFO;
    BeginInfo.flags = VK_COMMAND_BUFFER_USAGE_ONE_TIME_SUBMIT_BIT;
    vkBeginCommandBuffer(Sync.CommandBuffer, &BeginInfo);

    if (Sync.TimestampQueryPool != VK_NULL_HANDLE)
    {
        vkCmdResetQueryPool(Sync.CommandBuffer, Sync.TimestampQueryPool, 0, GMaxTimestampQueriesPerFrame);
        Sync.NextQueryIndex = 0;
        Sync.PendingTimestamps.clear();
    }

    // Bind global Bindless Descriptor Set (Set 0) once for both Graphics and Compute
    vkCmdBindDescriptorSets(Sync.CommandBuffer, VK_PIPELINE_BIND_POINT_GRAPHICS, SharedPipelineLayout, 0, 1, &BindlessDescriptorSet, 0, nullptr);
    vkCmdBindDescriptorSets(Sync.CommandBuffer, VK_PIPELINE_BIND_POINT_COMPUTE, SharedPipelineLayout, 0, 1, &BindlessDescriptorSet, 0, nullptr);

    RecordCommandPacket(Sync.CommandBuffer, *Job.Packet, Sync, ImageIndex);

    vkEndCommandBuffer(Sync.CommandBuffer);

    const uint64 SignalVal = NextTimelineValue.fetch_add(1, std::memory_order_acq_rel);
    Sync.SubmittedTimelineValue = SignalVal;

    VkSemaphoreSubmitInfo WaitSem{};
    WaitSem.sType = VK_STRUCTURE_TYPE_SEMAPHORE_SUBMIT_INFO;
    WaitSem.semaphore = Sync.ImageAvailableSemaphore;
    WaitSem.stageMask = VK_PIPELINE_STAGE_2_COLOR_ATTACHMENT_OUTPUT_BIT;

    VkCommandBufferSubmitInfo CmdSub{};
    CmdSub.sType = VK_STRUCTURE_TYPE_COMMAND_BUFFER_SUBMIT_INFO;
    CmdSub.commandBuffer = Sync.CommandBuffer;

    VkSemaphoreSubmitInfo SignalSems[2]{};
    SignalSems[0].sType = VK_STRUCTURE_TYPE_SEMAPHORE_SUBMIT_INFO;
    SignalSems[0].semaphore = TimelineSemaphore;
    SignalSems[0].value = SignalVal;
    SignalSems[0].stageMask = VK_PIPELINE_STAGE_2_ALL_COMMANDS_BIT;

    SignalSems[1].sType = VK_STRUCTURE_TYPE_SEMAPHORE_SUBMIT_INFO;
    SignalSems[1].semaphore = Sync.RenderFinishedSemaphore;
    SignalSems[1].stageMask = VK_PIPELINE_STAGE_2_ALL_COMMANDS_BIT;

    VkSubmitInfo2 SubInfo{};
    SubInfo.sType = VK_STRUCTURE_TYPE_SUBMIT_INFO_2;
    SubInfo.waitSemaphoreInfoCount = Job.bPresent ? 1u : 0u;
    SubInfo.pWaitSemaphoreInfos = Job.bPresent ? &WaitSem : nullptr;
    SubInfo.commandBufferInfoCount = 1;
    SubInfo.pCommandBufferInfos = &CmdSub;
    SubInfo.signalSemaphoreInfoCount = Job.bPresent ? 2u : 1u;
    SubInfo.pSignalSemaphoreInfos = SignalSems;

    {
        std::lock_guard QueueLock(GraphicsQueueMutex);
        check(vkQueueSubmit2(GraphicsQueue, 1, &SubInfo, VK_NULL_HANDLE) == VK_SUCCESS);

        if (Job.bPresent)
        {
            Viewport->Present(GraphicsQueue, Sync.RenderFinishedSemaphore, ImageIndex);
        }
    }

    CompletedFrames.fetch_add(1, std::memory_order_relaxed);
}

void FVulkanDynamicRHI::RecordCommandPacket(VkCommandBuffer Cmd, const FRHICommandPacket& Packet, FFrameSync& Sync, uint32 AcquiredImageIndex)
{
    for (const auto& E : Packet.Commands)
    {
        switch (E.Type)
        {
        case ERHICommandType::TransitionTexture:
        {
            if (!E.Texture) break;
            auto Tex = std::static_pointer_cast<FVulkanTexture>(E.Texture);
            if (Tex->bIsSwapchainImage && Viewport)
            {
                Tex = std::static_pointer_cast<FVulkanTexture>(Viewport->GetBackBufferByIndex(AcquiredImageIndex));
                if (!Tex) break;
            }
            const bool bDepth = IsDepthFormat(Tex->Desc.Format);
            const FBarrierState Src = ToBarrierState(E.BeforeAccess, bDepth);
            const FBarrierState Dst = ToBarrierState(E.AfterAccess, bDepth);

            VkImageMemoryBarrier2 Barrier{};
            Barrier.sType = VK_STRUCTURE_TYPE_IMAGE_MEMORY_BARRIER_2;
            Barrier.srcStageMask = Src.Stage;
            Barrier.srcAccessMask = Src.Access;
            Barrier.dstStageMask = Dst.Stage;
            Barrier.dstAccessMask = Dst.Access;
            Barrier.oldLayout = (E.BeforeAccess == ERHIAccess::Unknown) ? VK_IMAGE_LAYOUT_UNDEFINED : Src.Layout;
            Barrier.newLayout = Dst.Layout;
            Barrier.image = Tex->Image;
            Barrier.subresourceRange = {
                bDepth ? static_cast<VkImageAspectFlags>(VK_IMAGE_ASPECT_DEPTH_BIT) : static_cast<VkImageAspectFlags>(VK_IMAGE_ASPECT_COLOR_BIT),
                0, Tex->Desc.MipLevels, 0, 1
            };

            VkDependencyInfo Dep{};
            Dep.sType = VK_STRUCTURE_TYPE_DEPENDENCY_INFO;
            Dep.imageMemoryBarrierCount = 1;
            Dep.pImageMemoryBarriers = &Barrier;
            vkCmdPipelineBarrier2(Cmd, &Dep);
            Tex->CurrentLayout = Dst.Layout;
            break;
        }
        case ERHICommandType::BarrierBatch:
        {
            TArray<VkImageMemoryBarrier2> ImgBarriers;
            TArray<VkBufferMemoryBarrier2> BufBarriers;
            ImgBarriers.reserve(E.BarrierBatch.TextureBarriers.size());
            BufBarriers.reserve(E.BarrierBatch.BufferBarriers.size());

            for (const auto& TB : E.BarrierBatch.TextureBarriers)
            {
                if (!TB.Texture) continue;
                auto Tex = std::static_pointer_cast<FVulkanTexture>(TB.Texture);
                if (Tex->bIsSwapchainImage && Viewport)
                {
                    Tex = std::static_pointer_cast<FVulkanTexture>(Viewport->GetBackBufferByIndex(AcquiredImageIndex));
                    if (!Tex) continue;
                }
                const bool bDepth = IsDepthFormat(Tex->Desc.Format);
                const FBarrierState Src = ToBarrierState(TB.Before, bDepth);
                const FBarrierState Dst = ToBarrierState(TB.After, bDepth);

                VkImageMemoryBarrier2 B{};
                B.sType = VK_STRUCTURE_TYPE_IMAGE_MEMORY_BARRIER_2;
                B.srcStageMask = Src.Stage;
                B.srcAccessMask = Src.Access;
                B.dstStageMask = Dst.Stage;
                B.dstAccessMask = Dst.Access;
                B.oldLayout = (TB.Before == ERHIAccess::Unknown) ? VK_IMAGE_LAYOUT_UNDEFINED : Src.Layout;
                B.newLayout = Dst.Layout;
                B.image = Tex->Image;
                B.subresourceRange = {
                    bDepth ? static_cast<VkImageAspectFlags>(VK_IMAGE_ASPECT_DEPTH_BIT) : static_cast<VkImageAspectFlags>(VK_IMAGE_ASPECT_COLOR_BIT),
                    0, Tex->Desc.MipLevels, 0, 1
                };
                ImgBarriers.push_back(B);
                Tex->CurrentLayout = Dst.Layout;
            }

            for (const auto& BB : E.BarrierBatch.BufferBarriers)
            {
                if (!BB.Buffer) continue;
                auto Buf = std::static_pointer_cast<FVulkanBuffer>(BB.Buffer);
                const FBarrierState Src = ToBarrierState(BB.Before, false);
                const FBarrierState Dst = ToBarrierState(BB.After, false);

                VkBufferMemoryBarrier2 B{};
                B.sType = VK_STRUCTURE_TYPE_BUFFER_MEMORY_BARRIER_2;
                B.srcStageMask = Src.Stage;
                B.srcAccessMask = Src.Access;
                B.dstStageMask = Dst.Stage;
                B.dstAccessMask = Dst.Access;
                B.buffer = Buf->Buffer;
                B.offset = 0;
                B.size = VK_WHOLE_SIZE;
                BufBarriers.push_back(B);
            }

            if (!ImgBarriers.empty() || !BufBarriers.empty())
            {
                VkDependencyInfo Dep{};
                Dep.sType = VK_STRUCTURE_TYPE_DEPENDENCY_INFO;
                Dep.imageMemoryBarrierCount = static_cast<uint32>(ImgBarriers.size());
                Dep.pImageMemoryBarriers = ImgBarriers.empty() ? nullptr : ImgBarriers.data();
                Dep.bufferMemoryBarrierCount = static_cast<uint32>(BufBarriers.size());
                Dep.pBufferMemoryBarriers = BufBarriers.empty() ? nullptr : BufBarriers.data();
                vkCmdPipelineBarrier2(Cmd, &Dep);
            }
            break;
        }
        case ERHICommandType::TransitionBuffer:
        {
            if (!E.Buffer) break;
            auto Buf = std::static_pointer_cast<FVulkanBuffer>(E.Buffer);
            const FBarrierState Src = ToBarrierState(E.BeforeAccess, false);
            const FBarrierState Dst = ToBarrierState(E.AfterAccess, false);

            VkBufferMemoryBarrier2 Barrier{};
            Barrier.sType = VK_STRUCTURE_TYPE_BUFFER_MEMORY_BARRIER_2;
            Barrier.srcStageMask = Src.Stage;
            Barrier.srcAccessMask = Src.Access;
            Barrier.dstStageMask = Dst.Stage;
            Barrier.dstAccessMask = Dst.Access;
            Barrier.buffer = Buf->Buffer;
            Barrier.offset = 0;
            Barrier.size = VK_WHOLE_SIZE;

            VkDependencyInfo Dep{};
            Dep.sType = VK_STRUCTURE_TYPE_DEPENDENCY_INFO;
            Dep.bufferMemoryBarrierCount = 1;
            Dep.pBufferMemoryBarriers = &Barrier;
            vkCmdPipelineBarrier2(Cmd, &Dep);
            break;
        }
        case ERHICommandType::RHIMemoryBarrier:
        {
            const FBarrierState Src = ToBarrierState(E.BeforeAccess, false);
            const FBarrierState Dst = ToBarrierState(E.AfterAccess, false);

            VkMemoryBarrier2 Barrier{};
            Barrier.sType = VK_STRUCTURE_TYPE_MEMORY_BARRIER_2;
            Barrier.srcStageMask = Src.Stage;
            Barrier.srcAccessMask = Src.Access;
            Barrier.dstStageMask = Dst.Stage;
            Barrier.dstAccessMask = Dst.Access;

            VkDependencyInfo Dep{};
            Dep.sType = VK_STRUCTURE_TYPE_DEPENDENCY_INFO;
            Dep.memoryBarrierCount = 1;
            Dep.pMemoryBarriers = &Barrier;
            vkCmdPipelineBarrier2(Cmd, &Dep);
            break;
        }
        case ERHICommandType::BeginRendering:
        {
            TArray<VkRenderingAttachmentInfo> ColorAtts;
            ColorAtts.reserve(E.RenderingInfo.ColorAttachments.size());
            for (const auto& CA : E.RenderingInfo.ColorAttachments)
            {
                auto Tex = std::static_pointer_cast<FVulkanTexture>(CA.Texture);
                if (Tex->bIsSwapchainImage && Viewport)
                {
                    Tex = std::static_pointer_cast<FVulkanTexture>(Viewport->GetBackBufferByIndex(AcquiredImageIndex));
                }
                VkRenderingAttachmentInfo AI{};
                AI.sType = VK_STRUCTURE_TYPE_RENDERING_ATTACHMENT_INFO;
                AI.imageView = Tex->ImageView;
                AI.imageLayout = VK_IMAGE_LAYOUT_COLOR_ATTACHMENT_OPTIMAL;
                AI.loadOp = ToVkLoadOp(CA.LoadOp);
                AI.storeOp = ToVkStoreOp(CA.StoreOp);
                if (Tex->Desc.Format == EPixelFormat::R32_UINT)
                {
                    AI.clearValue.color.uint32[0] = 0;
                    AI.clearValue.color.uint32[1] = 0;
                    AI.clearValue.color.uint32[2] = 0;
                    AI.clearValue.color.uint32[3] = 0;
                }
                else
                {
                    AI.clearValue.color = { { CA.ClearColor.R, CA.ClearColor.G, CA.ClearColor.B, CA.ClearColor.A } };
                }
                ColorAtts.push_back(AI);
            }

            VkRenderingAttachmentInfo DepthAtt{};
            const bool bHasDepth = (E.RenderingInfo.DepthAttachment.Texture != nullptr);
            if (bHasDepth)
            {
                auto DTex = std::static_pointer_cast<FVulkanTexture>(E.RenderingInfo.DepthAttachment.Texture);
                DepthAtt.sType = VK_STRUCTURE_TYPE_RENDERING_ATTACHMENT_INFO;
                DepthAtt.imageView = DTex->ImageView;
                DepthAtt.imageLayout = VK_IMAGE_LAYOUT_DEPTH_STENCIL_ATTACHMENT_OPTIMAL;
                DepthAtt.loadOp = ToVkLoadOp(E.RenderingInfo.DepthAttachment.LoadOp);
                DepthAtt.storeOp = ToVkStoreOp(E.RenderingInfo.DepthAttachment.StoreOp);
                DepthAtt.clearValue.depthStencil = { E.RenderingInfo.DepthAttachment.ClearDepth, 0 };
            }

            VkRenderingInfo RI{};
            RI.sType = VK_STRUCTURE_TYPE_RENDERING_INFO;
            RI.renderArea = { { 0, 0 }, { static_cast<uint32>(E.RenderingInfo.RenderArea.X), static_cast<uint32>(E.RenderingInfo.RenderArea.Y) } };
            RI.layerCount = 1;
            RI.colorAttachmentCount = static_cast<uint32>(ColorAtts.size());
            RI.pColorAttachments = ColorAtts.data();
            RI.pDepthAttachment = bHasDepth ? &DepthAtt : nullptr;
            vkCmdBeginRendering(Cmd, &RI);
            break;
        }
        case ERHICommandType::EndRendering:
            vkCmdEndRendering(Cmd);
            break;
        case ERHICommandType::SetViewport:
        {
            VkViewport VP{ E.X, E.Y, E.Width, E.Height, E.MinDepth, E.MaxDepth };
            vkCmdSetViewport(Cmd, 0, 1, &VP);
            break;
        }
        case ERHICommandType::SetScissor:
        {
            VkRect2D Sc{ { static_cast<int32>(E.X), static_cast<int32>(E.Y) }, { static_cast<uint32>(E.Width), static_cast<uint32>(E.Height) } };
            vkCmdSetScissor(Cmd, 0, 1, &Sc);
            break;
        }
        case ERHICommandType::SetGraphicsPipeline:
        {
            auto PSO = std::static_pointer_cast<FVulkanGraphicsPipelineState>(E.Pipeline);
            vkCmdBindPipeline(Cmd, VK_PIPELINE_BIND_POINT_GRAPHICS, PSO->Pipeline);
            break;
        }
        case ERHICommandType::SetComputePipeline:
        {
            auto PSO = std::static_pointer_cast<FVulkanComputePipelineState>(E.ComputePipeline);
            vkCmdBindPipeline(Cmd, VK_PIPELINE_BIND_POINT_COMPUTE, PSO->Pipeline);
            break;
        }
        case ERHICommandType::SetPushConstants:
            vkCmdPushConstants(Cmd, SharedPipelineLayout, VK_SHADER_STAGE_ALL, 0, E.PushSize, E.PushData);
            break;
        case ERHICommandType::BindVertexBuffer:
        {
            auto Buf = std::static_pointer_cast<FVulkanBuffer>(E.Buffer);
            VkDeviceSize Offset = E.Offset;
            vkCmdBindVertexBuffers(Cmd, 0, 1, &Buf->Buffer, &Offset);
            break;
        }
        case ERHICommandType::BindIndexBuffer:
        {
            auto Buf = std::static_pointer_cast<FVulkanBuffer>(E.Buffer);
            vkCmdBindIndexBuffer(Cmd, Buf->Buffer, E.Offset, E.bIndexUInt32 ? VK_INDEX_TYPE_UINT32 : VK_INDEX_TYPE_UINT16);
            break;
        }
        case ERHICommandType::Draw:
            vkCmdDraw(Cmd, E.VertexCount, E.InstanceCount, E.FirstVertex, E.FirstInstance);
            break;
        case ERHICommandType::DrawIndexed:
            vkCmdDrawIndexed(Cmd, E.IndexCount, E.InstanceCount, E.FirstIndex, E.VertexOffset, E.FirstInstance);
            break;
        case ERHICommandType::DrawIndexedIndirectCount:
        {
            auto ArgBuf = std::static_pointer_cast<FVulkanBuffer>(E.Buffer);
            auto CntBuf = std::static_pointer_cast<FVulkanBuffer>(E.CountBuffer);
            vkCmdDrawIndexedIndirectCount(Cmd, ArgBuf->Buffer, E.Offset, CntBuf->Buffer, E.CountBufferOffset, E.MaxDrawCount, E.Stride);
            break;
        }
        case ERHICommandType::Dispatch:
            vkCmdDispatch(Cmd, E.GroupCountX, E.GroupCountY, E.GroupCountZ);
            break;
        case ERHICommandType::FillBuffer:
        {
            auto Buf = std::static_pointer_cast<FVulkanBuffer>(E.Buffer);
            vkCmdFillBuffer(Cmd, Buf->Buffer, E.Offset, E.SizeBytes == 0 ? VK_WHOLE_SIZE : E.SizeBytes, E.FillValue);
            break;
        }
        case ERHICommandType::UpdateBuffer:
        {
            if (E.Buffer && !E.UpdateBytes.empty())
            {
                E.Buffer->UpdateData(E.UpdateBytes.data(), E.UpdateBytes.size(), E.Offset);
            }
            break;
        }
        case ERHICommandType::BeginTimestamp:
            if (Sync.TimestampQueryPool != VK_NULL_HANDLE && Sync.NextQueryIndex + 1 < GMaxTimestampQueriesPerFrame)
            {
                const uint32 Q = Sync.NextQueryIndex++;
                vkCmdWriteTimestamp2(Cmd, VK_PIPELINE_STAGE_2_TOP_OF_PIPE_BIT, Sync.TimestampQueryPool, Q);
                Sync.PendingTimestamps.push_back({ E.TimestampName, Q, Q });
            }
            break;
        case ERHICommandType::EndTimestamp:
            if (Sync.TimestampQueryPool != VK_NULL_HANDLE && Sync.NextQueryIndex < GMaxTimestampQueriesPerFrame)
            {
                const uint32 Q = Sync.NextQueryIndex++;
                vkCmdWriteTimestamp2(Cmd, VK_PIPELINE_STAGE_2_BOTTOM_OF_PIPE_BIT, Sync.TimestampQueryPool, Q);
                for (auto It = Sync.PendingTimestamps.rbegin(); It != Sync.PendingTimestamps.rend(); ++It)
                {
                    if (It->PassName == E.TimestampName && It->EndQuery == It->StartQuery)
                    {
                        It->EndQuery = Q;
                        break;
                    }
                }
            }
            break;
        case ERHICommandType::ExecuteCustomNative:
            if (E.CustomNativeCallback)
            {
                E.CustomNativeCallback(Cmd);
                // Rebind global Bindless Descriptor Set (Set 0) after external pipeline/descriptor usage
                vkCmdBindDescriptorSets(Cmd, VK_PIPELINE_BIND_POINT_GRAPHICS, SharedPipelineLayout, 0, 1, &BindlessDescriptorSet, 0, nullptr);
                vkCmdBindDescriptorSets(Cmd, VK_PIPELINE_BIND_POINT_COMPUTE, SharedPipelineLayout, 0, 1, &BindlessDescriptorSet, 0, nullptr);
            }
            break;
        }
    }
}

float FVulkanDynamicRHI::GetPassGpuTimeMs(FStringView PassName) const
{
    std::lock_guard Lock(TimestampMutex);
    const auto It = PassGpuTimesMs.find(FString(PassName));
    return (It != PassGpuTimesMs.end()) ? It->second : 0.0f;
}

void FVulkanDynamicRHI::WaitIdle()
{
    if (Device != VK_NULL_HANDLE)
    {
        std::lock_guard QueueLock(GraphicsQueueMutex);
        vkDeviceWaitIdle(Device);
    }
}

void FVulkanDynamicRHI::Shutdown()
{
    StopRHIThread();
    WaitIdle();
    FlushDeferredDeletions(true);
    {
        std::lock_guard Lock(BindlessSlotMutex);
        FreeBindlessTextureSlots.clear();
        FreeBindlessSamplerSlots.clear();
        FreeBindlessStorageImageSlots.clear();
        FreeBindlessStorageBufferSlots.clear();
        NextBindlessTextureSlot.store(0, std::memory_order_relaxed);
        NextBindlessSamplerSlot.store(0, std::memory_order_relaxed);
        NextBindlessStorageImageSlot.store(0, std::memory_order_relaxed);
        NextBindlessStorageBufferSlot.store(0, std::memory_order_relaxed);
    }

    Viewport.reset();

    for (uint32 i = 0; i < GMaxFramesInFlight; ++i)
    {
        auto& Sync = FrameSyncs[i];
        if (Sync.ImageAvailableSemaphore) vkDestroySemaphore(Device, Sync.ImageAvailableSemaphore, nullptr);
        if (Sync.RenderFinishedSemaphore) vkDestroySemaphore(Device, Sync.RenderFinishedSemaphore, nullptr);
        if (Sync.TimestampQueryPool) vkDestroyQueryPool(Device, Sync.TimestampQueryPool, nullptr);
        if (Sync.CommandPool) vkDestroyCommandPool(Device, Sync.CommandPool, nullptr);
        Sync = {};
    }

    if (UploadCommandPool) vkDestroyCommandPool(Device, UploadCommandPool, nullptr);
    if (TimelineSemaphore) vkDestroySemaphore(Device, TimelineSemaphore, nullptr);
    if (SharedPipelineLayout) vkDestroyPipelineLayout(Device, SharedPipelineLayout, nullptr);
    if (BindlessDescriptorPool) vkDestroyDescriptorPool(Device, BindlessDescriptorPool, nullptr);
    if (BindlessSetLayout) vkDestroyDescriptorSetLayout(Device, BindlessSetLayout, nullptr);

    if (Allocator) { vmaDestroyAllocator(Allocator); Allocator = VK_NULL_HANDLE; }
    if (Device) { vkDestroyDevice(Device, nullptr); Device = VK_NULL_HANDLE; }
    if (DebugMessenger && vkDestroyDebugUtilsMessengerEXT)
    {
        vkDestroyDebugUtilsMessengerEXT(Instance, DebugMessenger, nullptr);
        DebugMessenger = VK_NULL_HANDLE;
    }
    if (Instance) { vkDestroyInstance(Instance, nullptr); Instance = VK_NULL_HANDLE; }

    GDynamicRHI = nullptr;
    UNICORN_LOG(LogVulkanRHI, Display, "VulkanRHI 已安全关闭（Validation Errors = %llu）",
        static_cast<unsigned long long>(ValidationErrors.load()));
}
