#include "DLSSContext.h"
#include "DynamicRHI.h"
#include "Logging/LogMacros.h"
#include "Misc/Paths.h"

#include <algorithm>
#include <cmath>
#include <cstring>
#include <filesystem>
#include <mutex>

#if defined(UNICORN_ENABLE_DLSS) && UNICORN_ENABLE_DLSS
#include <volk.h>
#include <nvsdk_ngx.h>
#include <nvsdk_ngx_vk.h>
#include <nvsdk_ngx_helpers_vk.h>
#include <nvsdk_ngx_defs_dlssd.h>
#include <nvsdk_ngx_helpers_dlssd.h>
#include <nvsdk_ngx_helpers_dlssd_vk.h>
#endif

namespace
{
#if defined(UNICORN_ENABLE_DLSS) && UNICORN_ENABLE_DLSS
    std::mutex           GNgxMutex;
    NVSDK_NGX_Parameter* GNgxCaps        = nullptr;
    VkDevice             GNgxDevice      = VK_NULL_HANDLE;
    bool                 GNgxInitialized = false;

    NVSDK_NGX_Handle*    GSrFeature      = nullptr;
    NVSDK_NGX_Parameter* GSrParams       = nullptr;
    FIntPoint            GSrRenderSize{ 0, 0 };
    FIntPoint            GSrOutputSize{ 0, 0 };
    EDLSSQualityMode     GSrQuality      = EDLSSQualityMode::DLAA;
    bool                 GSrAutoExp      = true;

    NVSDK_NGX_Handle*    GRrFeature      = nullptr;
    NVSDK_NGX_Parameter* GRrParams       = nullptr;
    FIntPoint            GRrRenderSize{ 0, 0 };
    FIntPoint            GRrOutputSize{ 0, 0 };
    EDLSSQualityMode     GRrQuality      = EDLSSQualityMode::DLAA;
    bool                 GRrAutoExp      = true;

    NVSDK_NGX_PerfQuality_Value ToNgxQuality(EDLSSQualityMode Mode)
    {
        switch (Mode)
        {
        case EDLSSQualityMode::DLAA:             return NVSDK_NGX_PerfQuality_Value_DLAA;
        case EDLSSQualityMode::Quality:          return NVSDK_NGX_PerfQuality_Value_MaxQuality;
        case EDLSSQualityMode::Balanced:         return NVSDK_NGX_PerfQuality_Value_Balanced;
        case EDLSSQualityMode::Performance:      return NVSDK_NGX_PerfQuality_Value_MaxPerf;
        case EDLSSQualityMode::UltraPerformance: return NVSDK_NGX_PerfQuality_Value_UltraPerformance;
        default:                                 return NVSDK_NGX_PerfQuality_Value_DLAA;
        }
    }

    NVSDK_NGX_Resource_VK MakeNgxResource(const FRHITextureRef& Tex, bool bReadWrite, bool bDepthAspect, bool& bOutOk)
    {
        bOutOk = false;
        NVSDK_NGX_Resource_VK Out{};
        if (!Tex || !GDynamicRHI) return Out;
        FRHINativeVulkanTextureInfo Info{};
        if (!GDynamicRHI->GetNativeVulkanTextureInfo(Tex, Info)) return Out;

        VkImageSubresourceRange Range{};
        Range.aspectMask = bDepthAspect ? VK_IMAGE_ASPECT_DEPTH_BIT : VK_IMAGE_ASPECT_COLOR_BIT;
        Range.baseMipLevel = 0;
        Range.levelCount = 1;
        Range.baseArrayLayer = 0;
        Range.layerCount = 1;
        Out = NVSDK_NGX_Create_ImageView_Resource_VK(
            static_cast<VkImageView>(Info.ImageView),
            static_cast<VkImage>(Info.Image),
            Range,
            static_cast<VkFormat>(Info.VkFormat),
            Info.Width,
            Info.Height,
            bReadWrite);
        bOutOk = true;
        return Out;
    }

    void ScheduleReleaseFeature(NVSDK_NGX_Handle* Handle, NVSDK_NGX_Parameter* Params, bool bImmediate)
    {
        if (!Handle && !Params) return;
        auto DoRelease = [Handle, Params]()
        {
            if (Handle)
            {
                if (Params) Params->Set(NVSDK_NGX_Parameter_FreeMemOnReleaseFeature, 1);
                NVSDK_NGX_VULKAN_ReleaseFeature(Handle);
            }
            if (Params)
            {
                NVSDK_NGX_VULKAN_DestroyParameters(Params);
            }
        };
        if (bImmediate || !GDynamicRHI)
        {
            DoRelease();
        }
        else
        {
            GDynamicRHI->EnqueueNativeDeferredDeletion(std::move(DoRelease));
        }
    }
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
    UNICORN_LOG(LogTemp, Display, "FNvidiaDLSSContext 已以无 NGX 模式初始化 (UNICORN_ENABLE_DLSS=0)，自动回退至 SVGF + TAA");
#endif
    return true;
}

void FNvidiaDLSSContext::ReleaseFeatureHandles()
{
#if defined(UNICORN_ENABLE_DLSS) && UNICORN_ENABLE_DLSS
    if (GDynamicRHI && (GSrFeature || GSrParams || GRrFeature || GRrParams))
    {
        GDynamicRHI->FlushRHIThread();
        GDynamicRHI->WaitIdle();
    }
    std::lock_guard Lock(GNgxMutex);
    ScheduleReleaseFeature(GSrFeature, GSrParams, true);
    GSrFeature = nullptr;
    GSrParams = nullptr;
    GSrRenderSize = { 0, 0 };
    GSrOutputSize = { 0, 0 };

    ScheduleReleaseFeature(GRrFeature, GRrParams, true);
    GRrFeature = nullptr;
    GRrParams = nullptr;
    GRrRenderSize = { 0, 0 };
    GRrOutputSize = { 0, 0 };
#endif
}

void FNvidiaDLSSContext::Shutdown()
{
    ReleaseFeatureHandles();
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
    Out.DisplaySize = { std::max(1, DisplaySize.X), std::max(1, DisplaySize.Y) };
    Out.Sharpness = Sharpness;

    if (Mode == EDLSSQualityMode::DLAA)
    {
        Out.RenderSize = Out.DisplaySize;
        Out.HaltonPhaseCount = 8;
        Out.MipLodBias = 0.0f;
        return Out;
    }

#if defined(UNICORN_ENABLE_DLSS) && UNICORN_ENABLE_DLSS
    if (GNgxInitialized && GNgxCaps && bDLSSSuperResAvailable)
    {
        unsigned int OptW = 0, OptH = 0, MaxW = 0, MaxH = 0, MinW = 0, MinH = 0;
        float OptSharp = 0.0f;
        NVSDK_NGX_Result Res = NGX_DLSS_GET_OPTIMAL_SETTINGS(
            GNgxCaps,
            static_cast<unsigned int>(Out.DisplaySize.X),
            static_cast<unsigned int>(Out.DisplaySize.Y),
            ToNgxQuality(Mode),
            &OptW, &OptH, &MaxW, &MaxH, &MinW, &MinH, &OptSharp);
        if (NVSDK_NGX_SUCCEED(Res) && OptW > 0 && OptH > 0)
        {
            Out.RenderSize = { static_cast<int32>(OptW), static_cast<int32>(OptH) };
            const float InvScale = static_cast<float>(Out.DisplaySize.X) / static_cast<float>(Out.RenderSize.X);
            Out.HaltonPhaseCount = std::max(8u, static_cast<uint32>(std::ceil(8.0f * InvScale * InvScale)));
            Out.MipLodBias = std::log2(static_cast<float>(Out.RenderSize.X) / static_cast<float>(Out.DisplaySize.X)) - 1.0f;
            return Out;
        }
    }
#endif

    const float Ratio = GetQualityScaleFactor(Mode);
    Out.RenderSize.X = std::max(1, static_cast<int32>(std::round(static_cast<float>(Out.DisplaySize.X) * Ratio)));
    Out.RenderSize.Y = std::max(1, static_cast<int32>(std::round(static_cast<float>(Out.DisplaySize.Y) * Ratio)));
    const float InvScale = static_cast<float>(Out.DisplaySize.X) / static_cast<float>(Out.RenderSize.X);
    Out.HaltonPhaseCount = std::max(8u, static_cast<uint32>(std::ceil(8.0f * InvScale * InvScale)));
    Out.MipLodBias = (Ratio < 0.999f) ? (std::log2(static_cast<float>(Out.RenderSize.X) / static_cast<float>(Out.DisplaySize.X)) - 1.0f) : 0.0f;
    return Out;
}

FDLSSOptimalSettings FNvidiaDLSSContext::GetOptimalRayReconSettings(const FIntPoint& DisplaySize, EDLSSQualityMode Mode) const
{
    FDLSSOptimalSettings Out;
    Out.DisplaySize = { std::max(1, DisplaySize.X), std::max(1, DisplaySize.Y) };
    Out.Sharpness = Sharpness;

    if (Mode == EDLSSQualityMode::DLAA)
    {
        Out.RenderSize = Out.DisplaySize;
        Out.HaltonPhaseCount = 8;
        Out.MipLodBias = 0.0f;
        return Out;
    }

#if defined(UNICORN_ENABLE_DLSS) && UNICORN_ENABLE_DLSS
    if (GNgxInitialized && GNgxCaps && bDLSSRayReconAvailable)
    {
        unsigned int OptW = 0, OptH = 0, MaxW = 0, MaxH = 0, MinW = 0, MinH = 0;
        float OptSharp = 0.0f;
        NVSDK_NGX_Result Res = NGX_DLSSD_GET_OPTIMAL_SETTINGS(
            GNgxCaps,
            static_cast<unsigned int>(Out.DisplaySize.X),
            static_cast<unsigned int>(Out.DisplaySize.Y),
            ToNgxQuality(Mode),
            &OptW, &OptH, &MaxW, &MaxH, &MinW, &MinH, &OptSharp);
        if (NVSDK_NGX_SUCCEED(Res) && OptW > 0 && OptH > 0)
        {
            Out.RenderSize = { static_cast<int32>(OptW), static_cast<int32>(OptH) };
            const float InvScale = static_cast<float>(Out.DisplaySize.X) / static_cast<float>(Out.RenderSize.X);
            Out.HaltonPhaseCount = std::max(8u, static_cast<uint32>(std::ceil(8.0f * InvScale * InvScale)));
            Out.MipLodBias = std::log2(static_cast<float>(Out.RenderSize.X) / static_cast<float>(Out.DisplaySize.X)) - 1.0f;
            return Out;
        }
    }
#endif

    return GetOptimalSettings(DisplaySize, Mode);
}

bool FNvidiaDLSSContext::EvaluateSuperResolution(void* VkCmdBuf, const FDLSSSuperResEvalDesc& Desc)
{
#if defined(UNICORN_ENABLE_DLSS) && UNICORN_ENABLE_DLSS
    if (!GNgxInitialized || !bDLSSSuperResAvailable || !VkCmdBuf) return false;
    std::lock_guard Lock(GNgxMutex);
    VkCommandBuffer Cmd = static_cast<VkCommandBuffer>(VkCmdBuf);

    bool bResetInternal = Desc.bReset;
    if (!GSrFeature ||
        GSrRenderSize.X != Desc.RenderSize.X || GSrRenderSize.Y != Desc.RenderSize.Y ||
        GSrOutputSize.X != Desc.OutputSize.X || GSrOutputSize.Y != Desc.OutputSize.Y ||
        GSrQuality != Desc.Quality || GSrAutoExp != bAutoExposure)
    {
        ScheduleReleaseFeature(GSrFeature, GSrParams, false);
        GSrFeature = nullptr;
        GSrParams = nullptr;

        NVSDK_NGX_Result PRes = NVSDK_NGX_VULKAN_AllocateParameters(&GSrParams);
        if (NVSDK_NGX_FAILED(PRes) || !GSrParams)
        {
            UNICORN_LOG(LogTemp, Error, "DLSS-SR AllocateParameters 失败: 0x%08x", static_cast<unsigned>(PRes));
            return false;
        }

        // Configure NVIDIA NGX DLSS 4 Transformer render presets for crisp image quality
        GSrParams->Set(NVSDK_NGX_Parameter_DLSS_Hint_Render_Preset_DLAA,             NVSDK_NGX_DLSS_Hint_Render_Preset_K);
        GSrParams->Set(NVSDK_NGX_Parameter_DLSS_Hint_Render_Preset_Quality,          NVSDK_NGX_DLSS_Hint_Render_Preset_K);
        GSrParams->Set(NVSDK_NGX_Parameter_DLSS_Hint_Render_Preset_Balanced,         NVSDK_NGX_DLSS_Hint_Render_Preset_K);
        GSrParams->Set(NVSDK_NGX_Parameter_DLSS_Hint_Render_Preset_Performance,      NVSDK_NGX_DLSS_Hint_Render_Preset_M);
        GSrParams->Set(NVSDK_NGX_Parameter_DLSS_Hint_Render_Preset_UltraPerformance, NVSDK_NGX_DLSS_Hint_Render_Preset_L);

        NVSDK_NGX_DLSS_Create_Params Create{};
        Create.Feature.InWidth        = static_cast<unsigned int>(Desc.RenderSize.X);
        Create.Feature.InHeight       = static_cast<unsigned int>(Desc.RenderSize.Y);
        Create.Feature.InTargetWidth  = static_cast<unsigned int>(Desc.OutputSize.X);
        Create.Feature.InTargetHeight = static_cast<unsigned int>(Desc.OutputSize.Y);
        Create.Feature.InPerfQualityValue = ToNgxQuality(Desc.Quality);
        Create.InFeatureCreateFlags =
            NVSDK_NGX_DLSS_Feature_Flags_IsHDR |
            NVSDK_NGX_DLSS_Feature_Flags_MVLowRes |
            NVSDK_NGX_DLSS_Feature_Flags_DepthInverted |
            (bAutoExposure ? NVSDK_NGX_DLSS_Feature_Flags_AutoExposure : 0);

        NVSDK_NGX_Result CRes = NGX_VULKAN_CREATE_DLSS_EXT1(GNgxDevice, Cmd, 1, 1, &GSrFeature, GSrParams, &Create);
        if (NVSDK_NGX_FAILED(CRes) || !GSrFeature)
        {
            UNICORN_LOG(LogTemp, Error, "DLSS-SR CreateFeature 失败: 0x%08x (%dx%d -> %dx%d)",
                static_cast<unsigned>(CRes), Desc.RenderSize.X, Desc.RenderSize.Y, Desc.OutputSize.X, Desc.OutputSize.Y);
            ScheduleReleaseFeature(nullptr, GSrParams, false);
            GSrParams = nullptr;
            GSrFeature = nullptr;
            return false;
        }

        GSrRenderSize = Desc.RenderSize;
        GSrOutputSize = Desc.OutputSize;
        GSrQuality = Desc.Quality;
        GSrAutoExp = bAutoExposure;
        bResetInternal = true;
        UNICORN_LOG(LogTemp, Display, "DLSS-SR 硬件特性已创建: %dx%d -> %dx%d (%s)",
            Desc.RenderSize.X, Desc.RenderSize.Y, Desc.OutputSize.X, Desc.OutputSize.Y, GetQualityModeName(Desc.Quality));
    }

    bool OkC = false, OkO = false, OkD = false, OkMV = false;
    NVSDK_NGX_Resource_VK ResColor  = MakeNgxResource(Desc.ColorInput, false, false, OkC);
    NVSDK_NGX_Resource_VK ResOut    = MakeNgxResource(Desc.ColorOutput, true, false, OkO);
    NVSDK_NGX_Resource_VK ResDepth  = MakeNgxResource(Desc.Depth, false, true, OkD);
    NVSDK_NGX_Resource_VK ResMV     = MakeNgxResource(Desc.MotionVectors, false, false, OkMV);
    if (!OkC || !OkO || !OkD || !OkMV) return false;

    NVSDK_NGX_VK_DLSS_Eval_Params Eval{};
    Eval.Feature.pInColor   = &ResColor;
    Eval.Feature.pInOutput  = &ResOut;
    Eval.Feature.InSharpness = Desc.Sharpness;
    Eval.pInDepth           = &ResDepth;
    Eval.pInMotionVectors   = &ResMV;
    Eval.InJitterOffsetX    = Desc.JitterOffsetPx.X;
    Eval.InJitterOffsetY    = Desc.JitterOffsetPx.Y;
    Eval.InMVScaleX         = Desc.MVScale.X;
    Eval.InMVScaleY         = Desc.MVScale.Y;
    Eval.InRenderSubrectDimensions = { static_cast<unsigned int>(Desc.RenderSize.X), static_cast<unsigned int>(Desc.RenderSize.Y) };
    Eval.InReset            = bResetInternal ? 1 : 0;
    Eval.InPreExposure      = 1.0f;
    Eval.InExposureScale    = 1.0f;

    NVSDK_NGX_Result ERes = NGX_VULKAN_EVALUATE_DLSS_EXT(Cmd, GSrFeature, GSrParams, &Eval);
    if (NVSDK_NGX_FAILED(ERes))
    {
        UNICORN_LOG(LogTemp, Error, "DLSS-SR EvaluateFeature 失败: 0x%08x", static_cast<unsigned>(ERes));
        return false;
    }
    return true;
#else
    (void)VkCmdBuf;
    (void)Desc;
    return false;
#endif
}

bool FNvidiaDLSSContext::EvaluateRayReconstruction(void* VkCmdBuf, const FDLSSRayReconEvalDesc& Desc)
{
#if defined(UNICORN_ENABLE_DLSS) && UNICORN_ENABLE_DLSS
    if (!GNgxInitialized || !bDLSSRayReconAvailable || !VkCmdBuf) return false;
    std::lock_guard Lock(GNgxMutex);
    VkCommandBuffer Cmd = static_cast<VkCommandBuffer>(VkCmdBuf);

    bool bResetInternal = Desc.bReset;
    if (!GRrFeature ||
        GRrRenderSize.X != Desc.RenderSize.X || GRrRenderSize.Y != Desc.RenderSize.Y ||
        GRrOutputSize.X != Desc.OutputSize.X || GRrOutputSize.Y != Desc.OutputSize.Y ||
        GRrQuality != Desc.Quality || GRrAutoExp != bAutoExposure)
    {
        ScheduleReleaseFeature(GRrFeature, GRrParams, false);
        GRrFeature = nullptr;
        GRrParams = nullptr;

        NVSDK_NGX_Result PRes = NVSDK_NGX_VULKAN_AllocateParameters(&GRrParams);
        if (NVSDK_NGX_FAILED(PRes) || !GRrParams)
        {
            UNICORN_LOG(LogTemp, Error, "DLRR AllocateParameters 失败: 0x%08x", static_cast<unsigned>(PRes));
            return false;
        }

        NVSDK_NGX_DLSSD_Create_Params Create{};
        Create.InDenoiseMode      = NVSDK_NGX_DLSS_Denoise_Mode_DLUnified;
        Create.InRoughnessMode    = NVSDK_NGX_DLSS_Roughness_Mode_Packed;
        Create.InUseHWDepth       = NVSDK_NGX_DLSS_Depth_Type_Linear;
        Create.InWidth            = static_cast<unsigned int>(Desc.RenderSize.X);
        Create.InHeight           = static_cast<unsigned int>(Desc.RenderSize.Y);
        Create.InTargetWidth      = static_cast<unsigned int>(Desc.OutputSize.X);
        Create.InTargetHeight     = static_cast<unsigned int>(Desc.OutputSize.Y);
        Create.InPerfQualityValue = ToNgxQuality(Desc.Quality);
        Create.InFeatureCreateFlags =
            NVSDK_NGX_DLSS_Feature_Flags_IsHDR |
            NVSDK_NGX_DLSS_Feature_Flags_MVLowRes |
            (bAutoExposure ? NVSDK_NGX_DLSS_Feature_Flags_AutoExposure : 0);

        for (const char* Hint : {
            NVSDK_NGX_Parameter_RayReconstruction_Hint_Render_Preset_DLAA,
            NVSDK_NGX_Parameter_RayReconstruction_Hint_Render_Preset_Quality,
            NVSDK_NGX_Parameter_RayReconstruction_Hint_Render_Preset_Balanced,
            NVSDK_NGX_Parameter_RayReconstruction_Hint_Render_Preset_Performance,
            NVSDK_NGX_Parameter_RayReconstruction_Hint_Render_Preset_UltraPerformance })
        {
            GRrParams->Set(Hint, NVSDK_NGX_RayReconstruction_Hint_Render_Preset_Default);
        }

        NVSDK_NGX_Result CRes = NGX_VULKAN_CREATE_DLSSD_EXT1(GNgxDevice, Cmd, 1, 1, &GRrFeature, GRrParams, &Create);
        if (NVSDK_NGX_FAILED(CRes) || !GRrFeature)
        {
            UNICORN_LOG(LogTemp, Error, "DLRR CreateFeature 失败: 0x%08x (%dx%d -> %dx%d)",
                static_cast<unsigned>(CRes), Desc.RenderSize.X, Desc.RenderSize.Y, Desc.OutputSize.X, Desc.OutputSize.Y);
            ScheduleReleaseFeature(nullptr, GRrParams, false);
            GRrParams = nullptr;
            GRrFeature = nullptr;
            return false;
        }

        GRrRenderSize = Desc.RenderSize;
        GRrOutputSize = Desc.OutputSize;
        GRrQuality = Desc.Quality;
        GRrAutoExp = bAutoExposure;
        bResetInternal = true;
        UNICORN_LOG(LogTemp, Display, "DLSS-RR(DLRR) 硬件特性已创建: %dx%d -> %dx%d (%s)",
            Desc.RenderSize.X, Desc.RenderSize.Y, Desc.OutputSize.X, Desc.OutputSize.Y, GetQualityModeName(Desc.Quality));
    }

    bool OkC = false, OkO = false, OkDA = false, OkSA = false, OkNR = false, OkZ = false, OkHD = false, OkMV = false;
    NVSDK_NGX_Resource_VK ResColor = MakeNgxResource(Desc.ColorInput, false, false, OkC);
    NVSDK_NGX_Resource_VK ResOut   = MakeNgxResource(Desc.ColorOutput, true, false, OkO);
    NVSDK_NGX_Resource_VK ResDiff  = MakeNgxResource(Desc.DiffuseAlbedo, false, false, OkDA);
    NVSDK_NGX_Resource_VK ResSpec  = MakeNgxResource(Desc.SpecularAlbedo, false, false, OkSA);
    NVSDK_NGX_Resource_VK ResNR    = MakeNgxResource(Desc.NormalRoughness, false, false, OkNR);
    NVSDK_NGX_Resource_VK ResDepth = MakeNgxResource(Desc.LinearDepth, false, false, OkZ);
    NVSDK_NGX_Resource_VK ResHitD  = MakeNgxResource(Desc.SpecHitDist, false, false, OkHD);
    NVSDK_NGX_Resource_VK ResMV    = MakeNgxResource(Desc.MotionVectors, false, false, OkMV);
    if (!OkC || !OkO || !OkDA || !OkSA || !OkNR || !OkZ || !OkHD || !OkMV) return false;

    float W2V[16]{};
    float V2C[16]{};
    std::memcpy(W2V, Desc.WorldToView.Data(), sizeof(W2V));
    std::memcpy(V2C, Desc.ViewToClip.Data(), sizeof(V2C));

    NVSDK_NGX_VK_DLSSD_Eval_Params Eval{};
    Eval.pInColor               = &ResColor;
    Eval.pInOutput              = &ResOut;
    Eval.pInDiffuseAlbedo       = &ResDiff;
    Eval.pInSpecularAlbedo      = &ResSpec;
    Eval.pInNormals             = &ResNR;
    Eval.pInRoughness           = &ResNR;
    Eval.pInDepth               = &ResDepth;
    Eval.pInSpecularHitDistance = &ResHitD;
    Eval.pInMotionVectors       = &ResMV;
    Eval.InRenderSubrectDimensions = { static_cast<unsigned int>(Desc.RenderSize.X), static_cast<unsigned int>(Desc.RenderSize.Y) };
    Eval.InJitterOffsetX        = Desc.JitterOffsetPx.X;
    Eval.InJitterOffsetY        = Desc.JitterOffsetPx.Y;
    Eval.InMVScaleX             = Desc.MVScale.X;
    Eval.InMVScaleY             = Desc.MVScale.Y;
    Eval.InReset                = bResetInternal ? 1 : 0;
    Eval.InPreExposure          = 1.0f;
    Eval.InExposureScale        = 1.0f;
    Eval.InFrameTimeDeltaInMsec = std::max(0.1f, Desc.FrameTimeDeltaMs);
    Eval.pInWorldToViewMatrix   = W2V;
    Eval.pInViewToClipMatrix    = V2C;

    NVSDK_NGX_Result ERes = NGX_VULKAN_EVALUATE_DLSSD_EXT(Cmd, GRrFeature, GRrParams, &Eval);
    if (NVSDK_NGX_FAILED(ERes))
    {
        UNICORN_LOG(LogTemp, Error, "DLRR EvaluateFeature 失败: 0x%08x", static_cast<unsigned>(ERes));
        return false;
    }
    return true;
#else
    (void)VkCmdBuf;
    (void)Desc;
    return false;
#endif
}
