#include "DLSSContext.h"
#include "DynamicRHI.h"
#include "Logging/LogMacros.h"
#include "Misc/Paths.h"

#include <cmath>
#include <filesystem>

#if defined(UNICORN_ENABLE_DLSS) && UNICORN_ENABLE_DLSS
#include <volk.h>
#include <nvsdk_ngx.h>
#include <nvsdk_ngx_vk.h>
#include <nvsdk_ngx_defs_dlssd.h>
#endif

namespace
{
#if defined(UNICORN_ENABLE_DLSS) && UNICORN_ENABLE_DLSS
    NVSDK_NGX_Parameter* GNgxCaps = nullptr;
    VkDevice GNgxDevice = VK_NULL_HANDLE;
    bool GNgxInitialized = false;
#endif
}

FNvidiaDLSSContext& FNvidiaDLSSContext::Get()
{
    static FNvidiaDLSSContext Instance;
    return Instance;
}

bool FNvidiaDLSSContext::Initialize(FDynamicRHI& RHI)
{
    if (bInitialized)
    {
        return true;
    }
    bInitialized = true;

#if defined(UNICORN_ENABLE_DLSS) && UNICORN_ENABLE_DLSS
    bDLSSSuperResAvailable = false;
    bDLSSRayReconAvailable = false;

    void* InstPtr = nullptr;
    void* PdPtr = nullptr;
    void* DevPtr = nullptr;
    void* GipaPtr = nullptr;
    void* GdpaPtr = nullptr;
    if (!RHI.GetNativeVulkanHandles(InstPtr, PdPtr, DevPtr, GipaPtr, GdpaPtr))
    {
        UNICORN_LOG(LogTemp, Warning, "FNvidiaDLSSContext: 当前 RHI 非 Vulkan，自动回退至 SVGF + TAA");
        return true;
    }

    const FString DataPathStr = FPaths::CacheDir() + "/NGX";
    std::error_code Ec;
    std::filesystem::create_directories(DataPathStr, Ec);
    const std::wstring DataPathW = std::filesystem::path(DataPathStr).wstring();
    const std::wstring ExeDirW = std::filesystem::path(FPaths::GetExecutableDir()).wstring();
    const wchar_t* FeaturePaths[] = { ExeDirW.c_str() };
    NVSDK_NGX_FeatureCommonInfo CommonInfo{};
    CommonInfo.PathListInfo.Path = FeaturePaths;
    CommonInfo.PathListInfo.Length = 1;

    NVSDK_NGX_Result Res = NVSDK_NGX_VULKAN_Init_with_ProjectID(
        "A1B2C3D4-E5F6-4789-8012-34567890ABCD",
        NVSDK_NGX_ENGINE_TYPE_CUSTOM,
        "0.1.0",
        DataPathW.c_str(),
        static_cast<VkInstance>(InstPtr),
        static_cast<VkPhysicalDevice>(PdPtr),
        static_cast<VkDevice>(DevPtr),
        reinterpret_cast<PFN_vkGetInstanceProcAddr>(GipaPtr),
        reinterpret_cast<PFN_vkGetDeviceProcAddr>(GdpaPtr),
        &CommonInfo,
        NVSDK_NGX_Version_API);

    if (NVSDK_NGX_SUCCEED(Res))
    {
        GNgxInitialized = true;
        GNgxDevice = static_cast<VkDevice>(DevPtr);
        Res = NVSDK_NGX_VULKAN_GetCapabilityParameters(&GNgxCaps);
        if (NVSDK_NGX_SUCCEED(Res) && GNgxCaps)
        {
            int SrAvail = 0;
            int RrAvail = 0;
            if (NVSDK_NGX_SUCCEED(GNgxCaps->Get(NVSDK_NGX_Parameter_SuperSampling_Available, &SrAvail)))
            {
                bDLSSSuperResAvailable = (SrAvail != 0);
            }
            if (NVSDK_NGX_SUCCEED(GNgxCaps->Get(NVSDK_NGX_Parameter_SuperSamplingDenoising_Available, &RrAvail)))
            {
                bDLSSRayReconAvailable = (RrAvail != 0);
            }
            UNICORN_LOG(LogTemp, Display,
                "NVIDIA NGX SDK 初始化成功 | DLSS-SR=%s | DLSS-RR(DLRR)=%s",
                bDLSSSuperResAvailable ? "可用" : "不可用",
                bDLSSRayReconAvailable ? "可用" : "不可用");
        }
        else
        {
            UNICORN_LOG(LogTemp, Warning, "NVIDIA NGX GetCapabilityParameters 失败 (0x%08x)，回退至 SVGF + TAA", static_cast<unsigned>(Res));
        }
    }
    else
    {
        UNICORN_LOG(LogTemp, Warning,
            "NVIDIA NGX Vulkan Init 失败 (0x%08x，可能缺少 RTX 硬件/驱动扩展或运行在非 NGX 环境)，自动回退至 SVGF + TAA",
            static_cast<unsigned>(Res));
    }
#else
    (void)RHI;
    bDLSSSuperResAvailable = false;
    bDLSSRayReconAvailable = false;
    UNICORN_LOG(LogTemp, Display, "FNvidiaDLSSContext 已以 Stub 模式初始化 (UNICORN_ENABLE_DLSS=0)，自动回退至 SVGF + TAA");
#endif
    return true;
}

void FNvidiaDLSSContext::Shutdown()
{
#if defined(UNICORN_ENABLE_DLSS) && UNICORN_ENABLE_DLSS
    if (GNgxCaps)
    {
        NVSDK_NGX_VULKAN_DestroyParameters(GNgxCaps);
        GNgxCaps = nullptr;
    }
    if (GNgxInitialized)
    {
        NVSDK_NGX_VULKAN_Shutdown1(GNgxDevice);
        GNgxDevice = VK_NULL_HANDLE;
        GNgxInitialized = false;
    }
#endif
    bDLSSSuperResAvailable = false;
    bDLSSRayReconAvailable = false;
    bInitialized = false;
}

float FNvidiaDLSSContext::GetQualityScaleFactor(EDLSSQualityMode Mode)
{
    switch (Mode)
    {
    case EDLSSQualityMode::DLAA:             return 1.00f;
    case EDLSSQualityMode::Quality:          return 0.6667f;
    case EDLSSQualityMode::Balanced:         return 0.58f;
    case EDLSSQualityMode::Performance:      return 0.50f;
    case EDLSSQualityMode::UltraPerformance: return 0.3333f;
    default:                                 return 1.00f;
    }
}

const char* FNvidiaDLSSContext::GetQualityModeName(EDLSSQualityMode Mode)
{
    switch (Mode)
    {
    case EDLSSQualityMode::DLAA:             return "DLAA (1.0x)";
    case EDLSSQualityMode::Quality:          return "Quality (0.67x)";
    case EDLSSQualityMode::Balanced:         return "Balanced (0.58x)";
    case EDLSSQualityMode::Performance:      return "Performance (0.50x)";
    case EDLSSQualityMode::UltraPerformance: return "UltraPerformance (0.33x)";
    default:                                 return "DLAA (1.0x)";
    }
}

FDLSSOptimalSettings FNvidiaDLSSContext::GetOptimalSettings(const FIntPoint& DisplaySize, EDLSSQualityMode Mode) const
{
    FDLSSOptimalSettings Out;
    Out.DisplaySize = DisplaySize;
    Out.Sharpness = Sharpness;

    const float Ratio = GetQualityScaleFactor(Mode);
    Out.RenderSize.X = std::max(1, static_cast<int32>(std::round(static_cast<float>(DisplaySize.X) * Ratio)));
    Out.RenderSize.Y = std::max(1, static_cast<int32>(std::round(static_cast<float>(DisplaySize.Y) * Ratio)));

    const float InvScale = (Out.RenderSize.X > 0)
        ? (static_cast<float>(DisplaySize.X) / static_cast<float>(Out.RenderSize.X))
        : 1.0f;
    // NVIDIA DLSS Programming Guide: PhaseCount = ceil(8 * ScaleFactor^2), MipBias = log2(Render/Display) - 1.0
    Out.HaltonPhaseCount = std::max(8u, static_cast<uint32>(std::ceil(8.0f * InvScale * InvScale)));
    Out.MipLodBias = (Ratio < 0.999f) ? (std::log2(static_cast<float>(Out.RenderSize.X) / static_cast<float>(DisplaySize.X)) - 1.0f) : 0.0f;
    return Out;
}
