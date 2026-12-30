#include "VulkanInternal.h"

#include <SDL.h>
#include <SDL_vulkan.h>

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
    RenderFinishedSemaphores.clear();
    RenderFinishedSemaphores.resize(ActualCount, VK_NULL_HANDLE);

    VkSemaphoreCreateInfo BinSemInfo{};
    BinSemInfo.sType = VK_STRUCTURE_TYPE_SEMAPHORE_CREATE_INFO;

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
        check(vkCreateSemaphore(RHI->Device, &BinSemInfo, nullptr, &RenderFinishedSemaphores[i]) == VK_SUCCESS);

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
    for (VkSemaphore Sem : RenderFinishedSemaphores)
    {
        if (Sem != VK_NULL_HANDLE && RHI && RHI->Device != VK_NULL_HANDLE)
        {
            vkDestroySemaphore(RHI->Device, Sem, nullptr);
        }
    }
    RenderFinishedSemaphores.clear();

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

VkSemaphore FVulkanViewport::GetRenderFinishedSemaphore(uint32 ImageIndex) const
{
    if (RenderFinishedSemaphores.empty())
    {
        return VK_NULL_HANDLE;
    }
    return RenderFinishedSemaphores[ImageIndex % RenderFinishedSemaphores.size()];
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
    if (Res == VK_ERROR_OUT_OF_DATE_KHR || Res == VK_ERROR_SURFACE_LOST_KHR)
    {
        UNICORN_LOG(LogVulkanRHI, Warning, "vkAcquireNextImageKHR 需要重建交换链: VkResult=%d", static_cast<int>(Res));
        bNeedsResize.store(true, std::memory_order_release);
        return false;
    }
    if (Res == VK_SUBOPTIMAL_KHR)
    {
        UNICORN_LOG(LogVulkanRHI, Warning, "vkAcquireNextImageKHR 返回 VK_SUBOPTIMAL_KHR，标记重建交换链");
        bNeedsResize.store(true, std::memory_order_release);
    }
    else if (Res != VK_SUCCESS)
    {
        UNICORN_LOG(LogVulkanRHI, Error, "vkAcquireNextImageKHR 失败: VkResult=%d", static_cast<int>(Res));
        bNeedsResize.store(true, std::memory_order_release);
        return false;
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
    if (Res == VK_ERROR_OUT_OF_DATE_KHR || Res == VK_SUBOPTIMAL_KHR || Res == VK_ERROR_SURFACE_LOST_KHR)
    {
        UNICORN_LOG(LogVulkanRHI, Warning, "vkQueuePresentKHR 需要重建交换链: VkResult=%d (ImageIndex=%u)", static_cast<int>(Res), ImageIndex);
        bNeedsResize.store(true, std::memory_order_release);
        return false;
    }
    if (Res != VK_SUCCESS)
    {
        UNICORN_LOG(LogVulkanRHI, Error, "vkQueuePresentKHR 失败: VkResult=%d (ImageIndex=%u)", static_cast<int>(Res), ImageIndex);
        bNeedsResize.store(true, std::memory_order_release);
        return false;
    }
    return true;
}
