#include "VulkanInternal.h"
#include "Misc/Paths.h"
#include "Profiling/ThreadTimelineProfiler.h"

#include <SDL.h>
#include <SDL_vulkan.h>
#include <filesystem>
#include <fstream>
#if defined(UNICORN_ENABLE_DLSS) && UNICORN_ENABLE_DLSS
#include <nvsdk_ngx.h>
#include <nvsdk_ngx_vk.h>
#endif

DEFINE_LOG_CATEGORY(LogVulkanRHI);

namespace VulkanInternal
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
}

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
    case EPixelFormat::R32G32_SFLOAT:      return VK_FORMAT_R32G32_SFLOAT;
    case EPixelFormat::R16G16B16A16_UNORM: return VK_FORMAT_R16G16B16A16_UNORM;
    case EPixelFormat::R16G16B16A16_SFLOAT:return VK_FORMAT_R16G16B16A16_SFLOAT;
    case EPixelFormat::R32G32B32A32_SFLOAT:return VK_FORMAT_R32G32B32A32_SFLOAT;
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

    LoadPipelineCache();

    VmaVulkanFunctions VmaFuncs{};
    VmaFuncs.vkGetInstanceProcAddr = vkGetInstanceProcAddr;
    VmaFuncs.vkGetDeviceProcAddr = vkGetDeviceProcAddr;
    if (bHasMemoryBudgetExt)
    {
        VmaFuncs.vkGetPhysicalDeviceMemoryProperties2KHR = vkGetPhysicalDeviceMemoryProperties2;
    }

    VmaAllocatorCreateInfo AllocInfo{};
    AllocInfo.vulkanApiVersion = VK_API_VERSION_1_3;
    AllocInfo.physicalDevice = PhysicalDevice;
    AllocInfo.device = Device;
    AllocInfo.instance = Instance;
    AllocInfo.flags = VMA_ALLOCATOR_CREATE_BUFFER_DEVICE_ADDRESS_BIT;
    if (bHasMemoryBudgetExt)
    {
        AllocInfo.flags |= VMA_ALLOCATOR_CREATE_EXT_MEMORY_BUDGET_BIT;
    }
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
        "Vulkan 1.3 RHI 初始化完成 | GPU: %s | DynamicRendering=%d Sync2=%d Timeline=%d Bindless=%d BDA=%d MeshShader=%d RayQuery=%d CalibratedTimestamps=%d | RHIThread=%d",
        Capabilities.DeviceName.c_str(),
        Capabilities.bDynamicRendering,
        Capabilities.bSynchronization2,
        Capabilities.bTimelineSemaphore,
        Capabilities.bDescriptorIndexing,
        Capabilities.bBufferDeviceAddress,
        Capabilities.bMeshShader,
        Capabilities.bRayQuery,
        Capabilities.bCalibratedTimestamps,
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

#if defined(UNICORN_ENABLE_DLSS) && UNICORN_ENABLE_DLSS
    {
        unsigned int NgxInstCount = 0, NgxDevCount = 0;
        const char** NgxInstExts = nullptr;
        const char** NgxDevExts = nullptr;
        if (NVSDK_NGX_SUCCEED(NVSDK_NGX_VULKAN_RequiredExtensions(&NgxInstCount, &NgxInstExts, &NgxDevCount, &NgxDevExts)))
        {
            uint32 AvailCount = 0;
            vkEnumerateInstanceExtensionProperties(nullptr, &AvailCount, nullptr);
            TArray<VkExtensionProperties> AvailExts(AvailCount);
            if (AvailCount > 0) vkEnumerateInstanceExtensionProperties(nullptr, &AvailCount, AvailExts.data());
            for (unsigned int i = 0; i < NgxInstCount; ++i)
            {
                const char* Req = NgxInstExts[i];
                if (!Req) continue;
                bool bFound = false;
                for (const auto& E : AvailExts)
                    if (std::strcmp(E.extensionName, Req) == 0) { bFound = true; break; }
                bool bDup = false;
                for (const char* Cur : Extensions)
                    if (std::strcmp(Cur, Req) == 0) { bDup = true; break; }
                if (bFound && !bDup) Extensions.push_back(Req);
            }
            const char* ExtraInstExts[] = {
                VK_KHR_GET_PHYSICAL_DEVICE_PROPERTIES_2_EXTENSION_NAME
            };
            for (const char* Req : ExtraInstExts)
            {
                bool bFound = false;
                for (const auto& E : AvailExts)
                    if (std::strcmp(E.extensionName, Req) == 0) { bFound = true; break; }
                bool bDup = false;
                for (const char* Cur : Extensions)
                    if (std::strcmp(Cur, Req) == 0) { bDup = true; break; }
                if (bFound && !bDup) Extensions.push_back(Req);
            }
        }
    }
#endif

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
    DebugInfo.pfnUserCallback = VulkanInternal::DebugCallback;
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

    // Probe optional extensions (Mesh Shader / Ray Query + Acceleration Structure)
    bool bHasMeshShaderExt = false;
    bool bHasASExt = false;
    bool bHasRQExt = false;
    bool bHasDeferredHostOps = false;
    uint32 ExtCount = 0;
    vkEnumerateDeviceExtensionProperties(PhysicalDevice, nullptr, &ExtCount, nullptr);
    TArray<VkExtensionProperties> Exts(ExtCount);
    vkEnumerateDeviceExtensionProperties(PhysicalDevice, nullptr, &ExtCount, Exts.data());
    for (const auto& E : Exts)
    {
        if (std::strcmp(E.extensionName, VK_EXT_MESH_SHADER_EXTENSION_NAME) == 0) bHasMeshShaderExt = true;
        if (std::strcmp(E.extensionName, VK_KHR_ACCELERATION_STRUCTURE_EXTENSION_NAME) == 0) bHasASExt = true;
        if (std::strcmp(E.extensionName, VK_KHR_RAY_QUERY_EXTENSION_NAME) == 0) bHasRQExt = true;
        if (std::strcmp(E.extensionName, VK_KHR_DEFERRED_HOST_OPERATIONS_EXTENSION_NAME) == 0) bHasDeferredHostOps = true;
#ifdef VK_EXT_memory_budget
        if (std::strcmp(E.extensionName, VK_EXT_MEMORY_BUDGET_EXTENSION_NAME) == 0) bHasMemoryBudgetExt = true;
#endif
#ifdef VK_EXT_calibrated_timestamps
        if (std::strcmp(E.extensionName, VK_EXT_CALIBRATED_TIMESTAMPS_EXTENSION_NAME) == 0) bHasEXTCalibratedTimestamps = true;
#endif
#ifdef VK_KHR_calibrated_timestamps
        if (std::strcmp(E.extensionName, VK_KHR_CALIBRATED_TIMESTAMPS_EXTENSION_NAME) == 0) bUseKHRCalibratedTimestamps = true;
#endif
    }

    Capabilities.bMeshShader = false;
#ifdef VK_EXT_mesh_shader
    if (bHasMeshShaderExt)
    {
        VkPhysicalDeviceMeshShaderFeaturesEXT MsFeats{};
        MsFeats.sType = VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_MESH_SHADER_FEATURES_EXT;
        VkPhysicalDeviceFeatures2 QueryMsFeats{};
        QueryMsFeats.sType = VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_FEATURES_2;
        QueryMsFeats.pNext = &MsFeats;
        vkGetPhysicalDeviceFeatures2(PhysicalDevice, &QueryMsFeats);

        VkPhysicalDeviceMeshShaderPropertiesEXT MsProps{};
        MsProps.sType = VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_MESH_SHADER_PROPERTIES_EXT;
        VkPhysicalDeviceProperties2 QueryMsProps{};
        QueryMsProps.sType = VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_PROPERTIES_2;
        QueryMsProps.pNext = &MsProps;
        vkGetPhysicalDeviceProperties2(PhysicalDevice, &QueryMsProps);

        if (MsFeats.taskShader == VK_TRUE && MsFeats.meshShader == VK_TRUE &&
            MsProps.maxMeshOutputVertices >= 256u && MsProps.maxMeshOutputPrimitives >= 128u)
        {
            Capabilities.bMeshShader = true;
        }
    }
#endif

    // Query Vulkan 1.2 core shaderInt64 + shaderBufferInt64Atomics for Nanite Compute SW Rasterizer
    {
        VkPhysicalDeviceVulkan12Features QueryFeat12{};
        QueryFeat12.sType = VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_VULKAN_1_2_FEATURES;
        VkPhysicalDeviceFeatures2 QueryFeats2{};
        QueryFeats2.sType = VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_FEATURES_2;
        QueryFeats2.pNext = &QueryFeat12;
        vkGetPhysicalDeviceFeatures2(PhysicalDevice, &QueryFeats2);
        Capabilities.bBufferInt64Atomics =
            (QueryFeats2.features.shaderInt64 == VK_TRUE &&
             QueryFeat12.shaderBufferInt64Atomics == VK_TRUE);
    }

    if (bHasASExt && bHasRQExt && bHasDeferredHostOps)
    {
        VkPhysicalDeviceAccelerationStructureFeaturesKHR AsFeats{};
        AsFeats.sType = VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_ACCELERATION_STRUCTURE_FEATURES_KHR;
        VkPhysicalDeviceRayQueryFeaturesKHR RqFeats{};
        RqFeats.sType = VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_RAY_QUERY_FEATURES_KHR;
        RqFeats.pNext = &AsFeats;
        VkPhysicalDeviceFeatures2 QueryFeats{};
        QueryFeats.sType = VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_FEATURES_2;
        QueryFeats.pNext = &RqFeats;
        vkGetPhysicalDeviceFeatures2(PhysicalDevice, &QueryFeats);

        if (AsFeats.accelerationStructure == VK_TRUE && RqFeats.rayQuery == VK_TRUE)
        {
            Capabilities.bRayQuery = true;
            bASUpdateAfterBind = (AsFeats.descriptorBindingAccelerationStructureUpdateAfterBind == VK_TRUE);

            VkPhysicalDeviceAccelerationStructurePropertiesKHR AsProps{};
            AsProps.sType = VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_ACCELERATION_STRUCTURE_PROPERTIES_KHR;
            VkPhysicalDeviceProperties2 QueryProps{};
            QueryProps.sType = VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_PROPERTIES_2;
            QueryProps.pNext = &AsProps;
            vkGetPhysicalDeviceProperties2(PhysicalDevice, &QueryProps);
            MinASScratchAlignment = std::max<uint32>(AsProps.minAccelerationStructureScratchOffsetAlignment, 1u);
        }
    }
    return true;
}

bool FVulkanDynamicRHI::CreateLogicalDevice()
{
    bool bDedicatedComputeFound = false;
    uint32 ProbedComputeFamily = GraphicsQueueFamily;
    {
        uint32 QFCount = 0;
        vkGetPhysicalDeviceQueueFamilyProperties(PhysicalDevice, &QFCount, nullptr);
        TArray<VkQueueFamilyProperties> QFProps(QFCount);
        vkGetPhysicalDeviceQueueFamilyProperties(PhysicalDevice, &QFCount, QFProps.data());
        for (uint32 i = 0; i < QFCount; ++i)
        {
            if ((QFProps[i].queueFlags & VK_QUEUE_COMPUTE_BIT) && !(QFProps[i].queueFlags & VK_QUEUE_GRAPHICS_BIT))
            {
                ProbedComputeFamily = i;
                bDedicatedComputeFound = true;
                break;
            }
        }
    }
    UNICORN_LOG(LogVulkanRHI, Display, "Async Compute Queue 探测: %s (Family=%u, 当前单队列提交模式 [M37-2b 预留])",
        bDedicatedComputeFound ? "检测到独立 Compute Queue Family" : "无独立 Compute Queue Family",
        ProbedComputeFamily);

    const float QueuePriorities[2] = { 1.0f, 0.8f };
    TArray<VkDeviceQueueCreateInfo> QueueCreateInfos;
    VkDeviceQueueCreateInfo GfxQueueInfo{};
    GfxQueueInfo.sType = VK_STRUCTURE_TYPE_DEVICE_QUEUE_CREATE_INFO;
    GfxQueueInfo.queueFamilyIndex = GraphicsQueueFamily;
    GfxQueueInfo.queueCount = 1;
    GfxQueueInfo.pQueuePriorities = &QueuePriorities[0];
    QueueCreateInfos.push_back(GfxQueueInfo);

    if (bDedicatedComputeFound && ProbedComputeFamily != GraphicsQueueFamily)
    {
        VkDeviceQueueCreateInfo CompQueueInfo{};
        CompQueueInfo.sType = VK_STRUCTURE_TYPE_DEVICE_QUEUE_CREATE_INFO;
        CompQueueInfo.queueFamilyIndex = ProbedComputeFamily;
        CompQueueInfo.queueCount = 1;
        CompQueueInfo.pQueuePriorities = &QueuePriorities[1];
        QueueCreateInfos.push_back(CompQueueInfo);
        AsyncComputeQueueFamily = ProbedComputeFamily;
    }
    else
    {
        AsyncComputeQueueFamily = GraphicsQueueFamily;
    }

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
    if (Capabilities.bBufferInt64Atomics)
    {
        Feat12.shaderBufferInt64Atomics = VK_TRUE;
    }

    VkPhysicalDeviceVulkan11Features Feat11{};
    Feat11.sType = VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_VULKAN_1_1_FEATURES;
    Feat11.pNext = &Feat12;
    Feat11.shaderDrawParameters = VK_TRUE;

    VkPhysicalDeviceFeatures2 Feat2{};
    Feat2.sType = VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_FEATURES_2;
    Feat2.pNext = &Feat11;
    Feat2.features.samplerAnisotropy = VK_TRUE;
    Feat2.features.multiDrawIndirect = VK_TRUE;
    Feat2.features.drawIndirectFirstInstance = VK_TRUE;
    Feat2.features.geometryShader = VK_TRUE;
    Feat2.features.fragmentStoresAndAtomics = VK_TRUE;
    if (Capabilities.bBufferInt64Atomics)
    {
        Feat2.features.shaderInt64 = VK_TRUE;
    }

    TArray<const char*> DeviceExtensions = { VK_KHR_SWAPCHAIN_EXTENSION_NAME };

    VkPhysicalDeviceAccelerationStructureFeaturesKHR AsFeats{};
    AsFeats.sType = VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_ACCELERATION_STRUCTURE_FEATURES_KHR;
    AsFeats.accelerationStructure = VK_TRUE;
    AsFeats.descriptorBindingAccelerationStructureUpdateAfterBind = bASUpdateAfterBind ? VK_TRUE : VK_FALSE;

    VkPhysicalDeviceRayQueryFeaturesKHR RqFeats{};
    RqFeats.sType = VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_RAY_QUERY_FEATURES_KHR;
    RqFeats.rayQuery = VK_TRUE;
    RqFeats.pNext = &AsFeats;

    void** FeatureTail = &Feat13.pNext;
    if (Capabilities.bRayQuery)
    {
        DeviceExtensions.push_back(VK_KHR_ACCELERATION_STRUCTURE_EXTENSION_NAME);
        DeviceExtensions.push_back(VK_KHR_RAY_QUERY_EXTENSION_NAME);
        DeviceExtensions.push_back(VK_KHR_DEFERRED_HOST_OPERATIONS_EXTENSION_NAME);
        *FeatureTail = &RqFeats;
        FeatureTail = &AsFeats.pNext;
    }

#ifdef VK_EXT_mesh_shader
    VkPhysicalDeviceMeshShaderFeaturesEXT MsFeats{};
    MsFeats.sType = VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_MESH_SHADER_FEATURES_EXT;
    MsFeats.taskShader = VK_TRUE;
    MsFeats.meshShader = VK_TRUE;
    if (Capabilities.bMeshShader)
    {
        DeviceExtensions.push_back(VK_EXT_MESH_SHADER_EXTENSION_NAME);
        *FeatureTail = &MsFeats;
        FeatureTail = &MsFeats.pNext;
    }
#endif
#ifdef VK_KHR_calibrated_timestamps
    if (bUseKHRCalibratedTimestamps)
    {
        DeviceExtensions.push_back(VK_KHR_CALIBRATED_TIMESTAMPS_EXTENSION_NAME);
    }
    else
#endif
#ifdef VK_EXT_calibrated_timestamps
    if (bHasEXTCalibratedTimestamps)
    {
        DeviceExtensions.push_back(VK_EXT_CALIBRATED_TIMESTAMPS_EXTENSION_NAME);
    }
#endif
#ifdef VK_EXT_memory_budget
    if (bHasMemoryBudgetExt)
    {
        DeviceExtensions.push_back(VK_EXT_MEMORY_BUDGET_EXTENSION_NAME);
    }
#endif

#if defined(UNICORN_ENABLE_DLSS) && UNICORN_ENABLE_DLSS
    {
        unsigned int NgxInstCount = 0, NgxDevCount = 0;
        const char** NgxInstExts = nullptr;
        const char** NgxDevExts = nullptr;
        if (NVSDK_NGX_SUCCEED(NVSDK_NGX_VULKAN_RequiredExtensions(&NgxInstCount, &NgxInstExts, &NgxDevCount, &NgxDevExts)))
        {
            uint32 AvailCount = 0;
            vkEnumerateDeviceExtensionProperties(PhysicalDevice, nullptr, &AvailCount, nullptr);
            TArray<VkExtensionProperties> AvailExts(AvailCount);
            if (AvailCount > 0) vkEnumerateDeviceExtensionProperties(PhysicalDevice, nullptr, &AvailCount, AvailExts.data());
            for (unsigned int i = 0; i < NgxDevCount; ++i)
            {
                const char* Req = NgxDevExts[i];
                if (!Req) continue;
                // Vulkan 1.2 core bufferDeviceAddress is already enabled; VUID-VkDeviceCreateInfo-pNext-04748 forbids VK_EXT_buffer_device_address alongside it.
                if (std::strcmp(Req, VK_EXT_BUFFER_DEVICE_ADDRESS_EXTENSION_NAME) == 0) continue;
                bool bFound = false;
                for (const auto& E : AvailExts)
                    if (std::strcmp(E.extensionName, Req) == 0) { bFound = true; break; }
                bool bDup = false;
                for (const char* Cur : DeviceExtensions)
                    if (std::strcmp(Cur, Req) == 0) { bDup = true; break; }
                if (bFound && !bDup) DeviceExtensions.push_back(Req);
            }
            const char* ExtraDevExts[] = {
                "VK_NVX_binary_import",
                "VK_NVX_image_view_handle",
                VK_KHR_PUSH_DESCRIPTOR_EXTENSION_NAME
            };
            for (const char* Req : ExtraDevExts)
            {
                bool bFound = false;
                for (const auto& E : AvailExts)
                    if (std::strcmp(E.extensionName, Req) == 0) { bFound = true; break; }
                bool bDup = false;
                for (const char* Cur : DeviceExtensions)
                    if (std::strcmp(Cur, Req) == 0) { bDup = true; break; }
                if (bFound && !bDup) DeviceExtensions.push_back(Req);
            }
        }
    }
#endif

    VkDeviceCreateInfo DevInfo{};
    DevInfo.sType = VK_STRUCTURE_TYPE_DEVICE_CREATE_INFO;
    DevInfo.pNext = &Feat2;
    DevInfo.queueCreateInfoCount = static_cast<uint32>(QueueCreateInfos.size());
    DevInfo.pQueueCreateInfos = QueueCreateInfos.data();
    DevInfo.enabledExtensionCount = static_cast<uint32>(DeviceExtensions.size());
    DevInfo.ppEnabledExtensionNames = DeviceExtensions.data();

    if (vkCreateDevice(PhysicalDevice, &DevInfo, nullptr, &Device) != VK_SUCCESS)
    {
        UNICORN_LOG(LogVulkanRHI, Error, "vkCreateDevice 失败（请确认显卡驱动支持 Vulkan 1.3 DynamicRendering/Sync2/Bindless/BDA）");
        return false;
    }

    volkLoadDevice(Device);
    vkGetDeviceQueue(Device, GraphicsQueueFamily, 0, &GraphicsQueue);
    if (bDedicatedComputeFound && AsyncComputeQueueFamily != GraphicsQueueFamily)
    {
        vkGetDeviceQueue(Device, AsyncComputeQueueFamily, 0, &AsyncComputeQueue);
    }
    else
    {
        AsyncComputeQueue = GraphicsQueue;
    }

    Capabilities.bDynamicRendering = true;
    Capabilities.bSynchronization2 = true;
    Capabilities.bTimelineSemaphore = true;
    Capabilities.bDescriptorIndexing = true;
    Capabilities.bBufferDeviceAddress = true;
    Capabilities.bCalibratedTimestamps = false;

#if defined(_WIN32) || defined(__linux__)
    auto VerifyDomains = [](uint32 Count, const VkTimeDomainEXT* Domains) -> bool
    {
        bool bHasDev = false, bHasHost = false;
#ifdef _WIN32
        const VkTimeDomainEXT TargetHost = VK_TIME_DOMAIN_QUERY_PERFORMANCE_COUNTER_EXT;
#else
        const VkTimeDomainEXT TargetHost = VK_TIME_DOMAIN_CLOCK_MONOTONIC_RAW_EXT;
#endif
        for (uint32 i = 0; i < Count; ++i)
        {
            if (Domains[i] == VK_TIME_DOMAIN_DEVICE_EXT) bHasDev = true;
            if (Domains[i] == TargetHost) bHasHost = true;
        }
        return bHasDev && bHasHost;
    };

#ifdef VK_KHR_calibrated_timestamps
    if (bUseKHRCalibratedTimestamps && vkGetPhysicalDeviceCalibrateableTimeDomainsKHR && vkGetCalibratedTimestampsKHR)
    {
        uint32 DomCount = 0;
        if (vkGetPhysicalDeviceCalibrateableTimeDomainsKHR(PhysicalDevice, &DomCount, nullptr) == VK_SUCCESS && DomCount > 0)
        {
            TArray<VkTimeDomainKHR> Doms(DomCount);
            if (vkGetPhysicalDeviceCalibrateableTimeDomainsKHR(PhysicalDevice, &DomCount, Doms.data()) == VK_SUCCESS &&
                VerifyDomains(DomCount, Doms.data()))
            {
                Capabilities.bCalibratedTimestamps = true;
            }
        }
    }
#endif
#ifdef VK_EXT_calibrated_timestamps
    if (!Capabilities.bCalibratedTimestamps && bHasEXTCalibratedTimestamps &&
        vkGetPhysicalDeviceCalibrateableTimeDomainsEXT && vkGetCalibratedTimestampsEXT)
    {
        uint32 DomCount = 0;
        if (vkGetPhysicalDeviceCalibrateableTimeDomainsEXT(PhysicalDevice, &DomCount, nullptr) == VK_SUCCESS && DomCount > 0)
        {
            TArray<VkTimeDomainEXT> Doms(DomCount);
            if (vkGetPhysicalDeviceCalibrateableTimeDomainsEXT(PhysicalDevice, &DomCount, Doms.data()) == VK_SUCCESS &&
                VerifyDomains(DomCount, Doms.data()))
            {
                bUseKHRCalibratedTimestamps = false;
                Capabilities.bCalibratedTimestamps = true;
            }
        }
    }
#endif
#endif
    FThreadTimelineProfiler::Get().SetGpuLaneCalibrated(Capabilities.bCalibratedTimestamps);
    return true;
}

bool FVulkanDynamicRHI::SampleCalibratedTimestamps(uint64& OutGpuTicks, uint64& OutCpuUs) const
{
    OutGpuTicks = 0;
    OutCpuUs = 0;
#if defined(_WIN32) || defined(__linux__)
    if (!Capabilities.bCalibratedTimestamps || Device == VK_NULL_HANDLE)
    {
        return false;
    }
    VkCalibratedTimestampInfoEXT Infos[2]{};
    Infos[0].sType = VK_STRUCTURE_TYPE_CALIBRATED_TIMESTAMP_INFO_EXT;
    Infos[0].timeDomain = VK_TIME_DOMAIN_DEVICE_EXT;
    Infos[1].sType = VK_STRUCTURE_TYPE_CALIBRATED_TIMESTAMP_INFO_EXT;
#ifdef _WIN32
    Infos[1].timeDomain = VK_TIME_DOMAIN_QUERY_PERFORMANCE_COUNTER_EXT;
#else
    Infos[1].timeDomain = VK_TIME_DOMAIN_CLOCK_MONOTONIC_RAW_EXT;
#endif
    uint64 Timestamps[2]{};
    uint64 MaxDeviation = 0;
    VkResult Res = VK_ERROR_EXTENSION_NOT_PRESENT;
#ifdef VK_KHR_calibrated_timestamps
    if (bUseKHRCalibratedTimestamps && vkGetCalibratedTimestampsKHR)
    {
        Res = vkGetCalibratedTimestampsKHR(Device, 2, Infos, Timestamps, &MaxDeviation);
    }
    else
#endif
#ifdef VK_EXT_calibrated_timestamps
    if (bHasEXTCalibratedTimestamps && vkGetCalibratedTimestampsEXT)
    {
        Res = vkGetCalibratedTimestampsEXT(Device, 2, Infos, Timestamps, &MaxDeviation);
    }
#endif
    if (Res == VK_SUCCESS)
    {
        OutGpuTicks = Timestamps[0];
        OutCpuUs = FThreadTimelineProfiler::Get().QpcToUs(Timestamps[1]);
        return true;
    }
#endif
    return false;
}

void FVulkanDynamicRHI::LoadPipelineCache()
{
    const FString CachePath = FPaths::PipelineCacheDir() + "/VulkanPipelineCache.bin";
    TArray<uint8> InitialData;
    {
        std::ifstream In(CachePath, std::ios::binary | std::ios::ate);
        if (In.is_open())
        {
            const std::streamsize Size = In.tellg();
            if (Size > 0)
            {
                InitialData.resize(static_cast<size_t>(Size));
                In.seekg(0, std::ios::beg);
                if (!In.read(reinterpret_cast<char*>(InitialData.data()), Size))
                {
                    InitialData.clear();
                }
            }
        }
    }

    VkPipelineCacheCreateInfo Info{};
    Info.sType = VK_STRUCTURE_TYPE_PIPELINE_CACHE_CREATE_INFO;
    Info.initialDataSize = InitialData.size();
    Info.pInitialData = InitialData.empty() ? nullptr : InitialData.data();

    if (vkCreatePipelineCache(Device, &Info, nullptr, &PipelineCache) != VK_SUCCESS)
    {
        // Fallback to an empty cache if driver rejects stale binary data
        Info.initialDataSize = 0;
        Info.pInitialData = nullptr;
        if (vkCreatePipelineCache(Device, &Info, nullptr, &PipelineCache) == VK_SUCCESS)
        {
            UNICORN_LOG(LogVulkanRHI, Warning, "VkPipelineCache 缓存已失效，已重建空缓存: %s", CachePath.c_str());
        }
        else
        {
            PipelineCache = VK_NULL_HANDLE;
            UNICORN_LOG(LogVulkanRHI, Warning, "vkCreatePipelineCache 失败，将不使用管线缓存");
        }
        return;
    }

    if (!InitialData.empty())
    {
        UNICORN_LOG(LogVulkanRHI, Display, "已加载 VkPipelineCache 磁盘缓存: %s (%zu 字节)", CachePath.c_str(), InitialData.size());
    }
    else
    {
        UNICORN_LOG(LogVulkanRHI, Display, "已初始化空 VkPipelineCache（退出时将持久化至 %s）", CachePath.c_str());
    }
}

void FVulkanDynamicRHI::SavePipelineCache()
{
    if (Device == VK_NULL_HANDLE || PipelineCache == VK_NULL_HANDLE)
    {
        return;
    }

    size_t DataSize = 0;
    if (vkGetPipelineCacheData(Device, PipelineCache, &DataSize, nullptr) == VK_SUCCESS && DataSize > 0)
    {
        TArray<uint8> Data(DataSize);
        if (vkGetPipelineCacheData(Device, PipelineCache, &DataSize, Data.data()) == VK_SUCCESS && DataSize > 0)
        {
            std::error_code Ec;
            std::filesystem::create_directories(FPaths::PipelineCacheDir(), Ec);
            const FString CachePath = FPaths::PipelineCacheDir() + "/VulkanPipelineCache.bin";
            std::ofstream Out(CachePath, std::ios::binary | std::ios::trunc);
            if (Out.is_open())
            {
                Out.write(reinterpret_cast<const char*>(Data.data()), static_cast<std::streamsize>(DataSize));
                Out.close();
                UNICORN_LOG(LogVulkanRHI, Display, "已保存 VkPipelineCache 磁盘缓存: %s (%zu 字节)", CachePath.c_str(), DataSize);
            }
        }
    }

    vkDestroyPipelineCache(Device, PipelineCache, nullptr);
    PipelineCache = VK_NULL_HANDLE;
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
        if (vkCreateSemaphore(Device, &BinSemInfo, nullptr, &Sync.ImageAvailableSemaphore) != VK_SUCCESS)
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
        // Per-frame Linear Staging Ring Buffer (8 MB initial, auto-grow on demand)
        constexpr uint64 InitialStagingBytes = 8ull * 1024 * 1024;
        VkBufferCreateInfo BufInfo{};
        BufInfo.sType = VK_STRUCTURE_TYPE_BUFFER_CREATE_INFO;
        BufInfo.size = InitialStagingBytes;
        BufInfo.usage = VK_BUFFER_USAGE_TRANSFER_SRC_BIT;
        if (Capabilities.bRayQuery)
        {
            BufInfo.usage |= VK_BUFFER_USAGE_ACCELERATION_STRUCTURE_BUILD_INPUT_READ_ONLY_BIT_KHR | VK_BUFFER_USAGE_SHADER_DEVICE_ADDRESS_BIT;
        }
        BufInfo.sharingMode = VK_SHARING_MODE_EXCLUSIVE;
        VmaAllocationCreateInfo VmaInfo{};
        VmaInfo.usage = VMA_MEMORY_USAGE_AUTO;
        VmaInfo.flags = VMA_ALLOCATION_CREATE_HOST_ACCESS_SEQUENTIAL_WRITE_BIT | VMA_ALLOCATION_CREATE_MAPPED_BIT;
        VmaAllocationInfo ResultInfo{};
        if (vmaCreateBuffer(Allocator, &BufInfo, &VmaInfo, &Sync.StagingBuffer, &Sync.StagingAllocation, &ResultInfo) != VK_SUCCESS)
        {
            return false;
        }
        Sync.StagingMappedPtr = ResultInfo.pMappedData;
        if (Capabilities.bRayQuery)
        {
            VkBufferDeviceAddressInfo AddrInfo{};
            AddrInfo.sType = VK_STRUCTURE_TYPE_BUFFER_DEVICE_ADDRESS_INFO;
            AddrInfo.buffer = Sync.StagingBuffer;
            Sync.StagingDeviceAddress = vkGetBufferDeviceAddress(Device, &AddrInfo);
        }
        Sync.StagingCapacity = InitialStagingBytes;
        Sync.StagingHead = 0;
        Sync.ASScratchHead = 0;
    }
    return true;
}

bool FVulkanDynamicRHI::EnsureFrameStagingSpace(FFrameSync& Sync, uint64 NeededBytes, uint64 Alignment, uint64& OutOffset)
{
    if (NeededBytes == 0 || Allocator == VK_NULL_HANDLE)
    {
        return false;
    }
    const uint64 Align = std::max<uint64>(Alignment, 16ull);
    const uint64 AlignedHead = (Sync.StagingHead + Align - 1ull) & ~(Align - 1ull);
    if (Sync.StagingBuffer != VK_NULL_HANDLE && Sync.StagingMappedPtr && AlignedHead + NeededBytes <= Sync.StagingCapacity)
    {
        OutOffset = AlignedHead;
        Sync.StagingHead = AlignedHead + NeededBytes;
        return true;
    }

    const uint64 MinAlloc = (NeededBytes + (1024ull * 1024 - 1ull)) & ~(1024ull * 1024 - 1ull);
    const uint64 NewCapacity = std::max<uint64>(static_cast<uint64>(Sync.StagingCapacity) * 2ull, std::max<uint64>(MinAlloc, 8ull * 1024 * 1024));

    if (Sync.StagingBuffer != VK_NULL_HANDLE)
    {
        VmaAllocator VmaAlloc = Allocator;
        VkBuffer OldBuf = Sync.StagingBuffer;
        VmaAllocation OldAlloc = Sync.StagingAllocation;
        EnqueueDeferredDeletion([VmaAlloc, OldBuf, OldAlloc]() {
            if (VmaAlloc != VK_NULL_HANDLE && OldBuf != VK_NULL_HANDLE)
            {
                vmaDestroyBuffer(VmaAlloc, OldBuf, OldAlloc);
            }
        });
    }

    VkBufferCreateInfo BufInfo{};
    BufInfo.sType = VK_STRUCTURE_TYPE_BUFFER_CREATE_INFO;
    BufInfo.size = NewCapacity;
    BufInfo.usage = VK_BUFFER_USAGE_TRANSFER_SRC_BIT;
    if (Capabilities.bRayQuery)
    {
        BufInfo.usage |= VK_BUFFER_USAGE_ACCELERATION_STRUCTURE_BUILD_INPUT_READ_ONLY_BIT_KHR | VK_BUFFER_USAGE_SHADER_DEVICE_ADDRESS_BIT;
    }
    BufInfo.sharingMode = VK_SHARING_MODE_EXCLUSIVE;
    VmaAllocationCreateInfo VmaInfo{};
    VmaInfo.usage = VMA_MEMORY_USAGE_AUTO;
    VmaInfo.flags = VMA_ALLOCATION_CREATE_HOST_ACCESS_SEQUENTIAL_WRITE_BIT | VMA_ALLOCATION_CREATE_MAPPED_BIT;
    VmaAllocationInfo ResultInfo{};
    if (vmaCreateBuffer(Allocator, &BufInfo, &VmaInfo, &Sync.StagingBuffer, &Sync.StagingAllocation, &ResultInfo) != VK_SUCCESS)
    {
        Sync.StagingBuffer = VK_NULL_HANDLE;
        Sync.StagingAllocation = VK_NULL_HANDLE;
        Sync.StagingMappedPtr = nullptr;
        Sync.StagingDeviceAddress = 0;
        Sync.StagingCapacity = 0;
        Sync.StagingHead = 0;
        return false;
    }
    Sync.StagingMappedPtr = ResultInfo.pMappedData;
    if (Capabilities.bRayQuery)
    {
        VkBufferDeviceAddressInfo AddrInfo{};
        AddrInfo.sType = VK_STRUCTURE_TYPE_BUFFER_DEVICE_ADDRESS_INFO;
        AddrInfo.buffer = Sync.StagingBuffer;
        Sync.StagingDeviceAddress = vkGetBufferDeviceAddress(Device, &AddrInfo);
    }
    Sync.StagingCapacity = NewCapacity;
    OutOffset = 0;
    Sync.StagingHead = NeededBytes;
    return true;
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

void FVulkanDynamicRHI::ImmediateSubmit(const std::function<void(VkCommandBuffer)>& RecordFn)
{
    if (CompletedFrames.load(std::memory_order_relaxed) > 0)
    {
        const uint64 Count = RuntimeImmediateSubmitCount.fetch_add(1, std::memory_order_relaxed) + 1;
        UNICORN_LOG(LogVulkanRHI, Warning, "检测到运行期帧循环 ImmediateSubmit (累计=%llu)", static_cast<unsigned long long>(Count));
    }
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
    {
        std::lock_guard Lock(PendingASMutex);
        PendingASBuilds.clear();
    }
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
        Sync.ASScratchBuffer.reset();
        if (Sync.StagingBuffer && Allocator) vmaDestroyBuffer(Allocator, Sync.StagingBuffer, Sync.StagingAllocation);
        if (Sync.ImageAvailableSemaphore) vkDestroySemaphore(Device, Sync.ImageAvailableSemaphore, nullptr);
        if (Sync.TimestampQueryPool) vkDestroyQueryPool(Device, Sync.TimestampQueryPool, nullptr);
        if (Sync.CommandPool) vkDestroyCommandPool(Device, Sync.CommandPool, nullptr);
        Sync = {};
        BoundTLASHandles[i] = VK_NULL_HANDLE;
        PerFrameASDescriptorSets[i] = VK_NULL_HANDLE;
    }
    // Flush deferred deletions queued by resetting per-frame ASScratchBuffers before destroying VMA allocator
    FlushDeferredDeletions(true);

    if (UploadCommandPool) vkDestroyCommandPool(Device, UploadCommandPool, nullptr);
    if (TimelineSemaphore) vkDestroySemaphore(Device, TimelineSemaphore, nullptr);
    SavePipelineCache();
    {
        std::lock_guard Lock(PipelineLayoutCacheMutex);
        for (const auto& [Key, Layout] : PipelineLayoutCache)
        {
            if (Layout != VK_NULL_HANDLE)
            {
                vkDestroyPipelineLayout(Device, Layout, nullptr);
            }
        }
        PipelineLayoutCache.clear();
    }
    if (SharedPipelineLayout) vkDestroyPipelineLayout(Device, SharedPipelineLayout, nullptr);
    if (ASDescriptorPool) vkDestroyDescriptorPool(Device, ASDescriptorPool, nullptr);
    if (ASSetLayout) vkDestroyDescriptorSetLayout(Device, ASSetLayout, nullptr);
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
