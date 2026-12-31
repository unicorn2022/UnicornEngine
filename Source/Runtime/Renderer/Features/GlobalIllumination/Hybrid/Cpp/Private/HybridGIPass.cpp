#include "HybridGIPass.h"

FHybridGIPass::FHybridGIPass()
{
    Desc.TypeName = "HybridGIPass";
    Desc.StageId = "GlobalIllumination";
    Desc.DisplayName = LOCTEXT("Pass_HybridGI", "全局光照: 混合 GI (SSGI+DDGI)");
    Desc.Category = LOCTEXT("Cat_GI", "全局光照");
    Desc.BriefDescription = LOCTEXT("Pass_HybridGI_Brief",
        "推荐默认 GI 方案：近景高频反弹与接触遮蔽由半分辨率 SSGI+SVGF 提供，屏幕外/背面与大空间漫反射能量由 DDGI 探针体积无缝补齐，在光照合成阶段按命中置信度融合。");
    Desc.Inputs = {
        { "SceneDepth",        LOCTEXT("Pin_Depth", "场景深度 (D32F)"),         LOCTEXT("Pin_Depth_D", "反向 Z 深度"), EPassPinDirection::Input, EPassResourceKind::Texture2D, EPixelFormat::D32_SFLOAT },
        { "HiZPyramid",        LOCTEXT("Pin_HiZ", "Hi-Z 深度金字塔"),           LOCTEXT("Pin_HiZ_D", "SSGI 粗粒度遮挡加速"), EPassPinDirection::Input, EPassResourceKind::Texture2D, EPixelFormat::R32_SFLOAT, 0.5f },
        { "GBuffer_NormalRoughness", LOCTEXT("Pin_GBuffer_NormalRoughness", "法线/粗糙度/清漆 (NormalRoughness)"), LOCTEXT("Pin_GBB_D", "八面体法线与粗糙度"), EPassPinDirection::Input, EPassResourceKind::Texture2D, EPixelFormat::R16G16B16A16_UNORM },
        { "MotionVector",      LOCTEXT("Pin_MV", "运动向量"),                   LOCTEXT("Pin_MV_D", "SSGI 时域重投影速度场"), EPassPinDirection::Input, EPassResourceKind::Texture2D, EPixelFormat::R16G16_SFLOAT },
        { "ShadowAtlas",       LOCTEXT("Pin_ShadowAtlas", "CSM 阴影图集"),      LOCTEXT("Pin_ShadowAtlas_D", "DDGI 太阳可见性"), EPassPinDirection::Input, EPassResourceKind::Texture2D, EPixelFormat::D32_SFLOAT },
        { "PrevSceneColorHDR", LOCTEXT("Pin_PrevHDR", "上帧光照颜色"),          LOCTEXT("Pin_PrevHDR_D", "多弹射能量反馈"), EPassPinDirection::Input, EPassResourceKind::Texture2D, EPixelFormat::R16G16B16A16_SFLOAT }
    };
    Desc.Outputs = {
        { "GIIrradiance",   LOCTEXT("Pin_HybridGI", "混合 GI 辐照度"),   LOCTEXT("Pin_HybridGI_D", "SSGI+DDGI 融合输出"), EPassPinDirection::Output, EPassResourceKind::Texture2D, EPixelFormat::R16G16B16A16_SFLOAT },
        { "SSGIIrradiance", LOCTEXT("Pin_SSGI", "SSGI 间接辐照度"),     LOCTEXT("Pin_SSGI_D", "RGB=间接光, A=命中置信度"), EPassPinDirection::Output, EPassResourceKind::Texture2D, EPixelFormat::R16G16B16A16_SFLOAT, 0.5f },
        { "DDGIIrradiance", LOCTEXT("Pin_DDGI", "DDGI 间接辐照度"),     LOCTEXT("Pin_DDGI_D", "全分辨率漫反射间接光"), EPassPinDirection::Output, EPassResourceKind::Texture2D, EPixelFormat::R16G16B16A16_SFLOAT },
        { "DDGIAtlas",      LOCTEXT("Pin_DDGIAtlas", "DDGI 探针图集"),  LOCTEXT("Pin_DDGIAtlas_D", "640×320 八面体辐照度图集"), EPassPinDirection::Output, EPassResourceKind::Texture2D, EPixelFormat::R16G16B16A16_SFLOAT }
    };
    Desc.PrivateResources = {
        { "SSGI_History", LOCTEXT("Res_HGI_SSGI", "SSGI 乒乓历史与噪声 LUT"), EPassResourceKind::Texture2D, "半分辨率 RGBA16F ×6 + 128²", 0, 24 * 1024 * 1024, true },
        { "DDGI_Atlases", LOCTEXT("Res_HGI_DDGI", "DDGI 双缓冲探针图集"),     EPassResourceKind::Texture2D, "640×320 / 1152×576 ×2",      0, 8 * 1024 * 1024, true }
    };
}

FPassMemoryFootprint FHybridGIPass::GetMemoryFootprint(const FIntPoint& ViewportSize) const
{
    FPassMemoryFootprint Total;
    if (SSGIPass)
    {
        const auto S = SSGIPass->GetMemoryFootprint(ViewportSize);
        Total.CpuPersistentBytes += S.CpuPersistentBytes;
        Total.GpuPersistentBytes += S.GpuPersistentBytes;
        Total.GpuTransientEstBytes += S.GpuTransientEstBytes;
    }
    if (DDGIPass)
    {
        const auto D = DDGIPass->GetMemoryFootprint(ViewportSize);
        Total.CpuPersistentBytes += D.CpuPersistentBytes;
        Total.GpuPersistentBytes += D.GpuPersistentBytes;
        Total.GpuTransientEstBytes += D.GpuTransientEstBytes;
    }
    return Total;
}
