#include "UIOverlayPass.h"
#include "AssetImporter.h"
#include "DynamicRHI.h"
#include "Logging/LogMacros.h"

#include <SDL.h>
#include <imgui.h>
#include <imgui_impl_sdl2.h>
#include <imgui_impl_vulkan.h>
#include <volk.h>

#include <algorithm>
#include <cmath>
#include <cstdio>
#include <filesystem>

namespace
{
    struct FHudDrawSnapshot
    {
        ImDrawData DrawData;
        TArray<ImDrawList*> OwnedLists;
        TArray<ImDrawList*> RawPtrs;

        ~FHudDrawSnapshot()
        {
            DrawData.CmdLists.Data = nullptr;
            DrawData.CmdLists.Size = 0;
            DrawData.CmdLists.Capacity = 0;
            for (ImDrawList* DL : OwnedLists) IM_DELETE(DL);
        }
    };

    TSharedPtr<FHudDrawSnapshot> CloneImDrawData(const ImDrawData* Src)
    {
        if (!Src || !Src->Valid) return nullptr;
        auto Snap = std::make_shared<FHudDrawSnapshot>();
        Snap->DrawData = *Src;
        Snap->OwnedLists.reserve(static_cast<size_t>(Src->CmdListsCount));
        Snap->RawPtrs.reserve(static_cast<size_t>(Src->CmdListsCount));
        for (int i = 0; i < Src->CmdListsCount; ++i)
        {
            ImDrawList* Copy = Src->CmdLists[i]->CloneOutput();
            Snap->OwnedLists.push_back(Copy);
            Snap->RawPtrs.push_back(Copy);
        }
        Snap->DrawData.CmdLists.Data = Snap->RawPtrs.data();
        Snap->DrawData.CmdLists.Size = static_cast<int>(Snap->RawPtrs.size());
        Snap->DrawData.CmdLists.Capacity = static_cast<int>(Snap->RawPtrs.capacity());
        return Snap;
    }

    VkFormat ToVkHudFormat(EPixelFormat Fmt)
    {
        switch (Fmt)
        {
        case EPixelFormat::B8G8R8A8_SRGB:  return VK_FORMAT_B8G8R8A8_SRGB;
        case EPixelFormat::B8G8R8A8_UNORM: return VK_FORMAT_B8G8R8A8_UNORM;
        case EPixelFormat::R8G8B8A8_SRGB:  return VK_FORMAT_R8G8B8A8_SRGB;
        default:                           return VK_FORMAT_R8G8B8A8_UNORM;
        }
    }

    bool IsSRGBFormat(EPixelFormat Fmt)
    {
        return Fmt == EPixelFormat::B8G8R8A8_SRGB || Fmt == EPixelFormat::R8G8B8A8_SRGB;
    }

    ImVec4 SRGBToLinearColor(ImVec4 C)
    {
        auto ToLin = [](float V) -> float
        {
            return (V <= 0.04045f) ? (V / 12.92f) : std::pow((V + 0.055f) / 1.055f, 2.4f);
        };
        return ImVec4(ToLin(C.x), ToLin(C.y), ToLin(C.z), C.w);
    }

    void CheckUiVkResult(VkResult Err)
    {
        if (Err != VK_SUCCESS)
        {
            UNICORN_LOG(LogTemp, Error, "UIOverlayPass Vulkan 错误: VkResult=%d", static_cast<int>(Err));
        }
    }
}

FUIOverlayPass::~FUIOverlayPass()
{
    Shutdown();
}

void FUIOverlayPass::ApplyDarkGoldCyanTheme(float DpiScale, bool bTargetIsSRGB)
{
    ImGuiStyle& S = ImGui::GetStyle();
    S = ImGuiStyle();
    S.WindowRounding = 8.0f;
    S.ChildRounding = 6.0f;
    S.FrameRounding = 5.0f;
    S.PopupRounding = 6.0f;
    S.GrabRounding = 4.0f;
    S.WindowBorderSize = 1.2f;
    S.FrameBorderSize = 1.0f;
    S.WindowPadding = ImVec2(12.0f, 10.0f);
    S.ItemSpacing = ImVec2(8.0f, 6.0f);
    if (DpiScale > 0.0f)
    {
        S.ScaleAllSizes(DpiScale);
    }

    auto* C = S.Colors;
    C[ImGuiCol_WindowBg]      = ImVec4(0.038f, 0.050f, 0.075f, 0.92f); // Deep dark obsidian
    C[ImGuiCol_ChildBg]       = ImVec4(0.048f, 0.062f, 0.092f, 0.84f);
    C[ImGuiCol_PopupBg]       = ImVec4(0.035f, 0.046f, 0.068f, 0.96f);
    C[ImGuiCol_Border]        = ImVec4(0.722f, 0.604f, 0.384f, 0.72f); // #B89A62 warm bronze
    C[ImGuiCol_Text]          = ImVec4(0.925f, 0.902f, 0.847f, 1.00f); // #ECE6D8 soft pale gold
    C[ImGuiCol_TextDisabled]  = ImVec4(0.560f, 0.600f, 0.650f, 1.00f);
    C[ImGuiCol_TitleBg]       = ImVec4(0.065f, 0.085f, 0.122f, 0.96f);
    C[ImGuiCol_TitleBgActive] = ImVec4(0.105f, 0.130f, 0.175f, 0.98f);
    C[ImGuiCol_Button]        = ImVec4(0.105f, 0.132f, 0.176f, 0.94f);
    C[ImGuiCol_ButtonHovered] = ImVec4(0.240f, 0.220f, 0.185f, 0.96f);
    C[ImGuiCol_ButtonActive]  = ImVec4(0.680f, 0.520f, 0.240f, 0.98f);
    C[ImGuiCol_FrameBg]       = ImVec4(0.082f, 0.108f, 0.150f, 0.92f);
    C[ImGuiCol_FrameBgHovered]= ImVec4(0.135f, 0.165f, 0.215f, 0.96f);
    C[ImGuiCol_Header]        = ImVec4(0.180f, 0.160f, 0.125f, 0.88f);
    C[ImGuiCol_HeaderHovered] = ImVec4(0.280f, 0.240f, 0.170f, 0.95f);
    C[ImGuiCol_Separator]     = ImVec4(0.722f, 0.604f, 0.384f, 0.42f);

    if (bTargetIsSRGB)
    {
        for (int i = 0; i < ImGuiCol_COUNT; ++i)
        {
            C[i] = SRGBToLinearColor(C[i]);
        }
    }
}

void FUIOverlayPass::LoadChineseFonts(float DpiScale)
{
    ImGuiIO& IO = ImGui::GetIO();
    static_assert(sizeof(ImWchar) == sizeof(uint16), "Expected 16-bit ImWchar");
    ImFontGlyphRangesBuilder Builder;
    Builder.AddRanges(IO.Fonts->GetGlyphRangesChineseSimplifiedCommon());
    Builder.AddText(
        "°，×±·—“”•…←↑→↓◆◇●○★☆▲▼■□、。！？：；（）；【】《》"
        "路明非楚子航凯撒诺昂热帕西零酒德麻衣康斯坦丁夏弥奥丁上杉绘梨衣越源稚生黑王"
        "卡塞尔学院路明泽势力龙王日本分部"
        "弗利加子弹折刀时零贤者之石无尘之地复刻狙击隐身火焰屏障冰封国度飞风王之瞳"
        "镜中世界昆古尼尔审判黑日童子切王权镰鼬领域侧写龙化血脉觉醒"
        "普攻跳跃攒气释放技能下坠破等石头剪刀布强控昏迷"
        "新手教程经典对决四人混战组队赛联机大厅规则速查本机建房加入房间准备开始"
        "跳过完成点击按任意键返回主菜单重新再来获胜失败平局倒计时回合阶段"
        "弈昕焉钮悬停切层观察剖面引导垂直立体战术欢迎来到领域右键拖动旋转视角"
        "教学木桩对手倾向暗选赢下回合抢占高地头顶光球亮起轰击伤害震屏开启穿透解除"
        "系统渲染管线设置选项顶层模式光栅化独立纯光追可见性延迟光照全局降噪器时域抗锯齿"
        "关闭曝光强度动态点光源体积云海切换全屏窗口化继续游戏分辨率当前帧耗时实测"
        "音音乐效静静音音量背景遮挡淡化上层平台自动开启龙焰审判王权镜碎总主控"
        "预览特效重播舞台演示陨石入场受击木桩阵营属性被动主动技能说明基础动作点击选择切换正在重置"
        "拽徽章滚轮缩放观看"
        "思考锁定胜负落败平局重新出拳结果揭晓待选透视"
        "一丁上下不与且世中为主久之乐也乱了争于云互交享亮人仅仍从仔他以仲任伍会伤位住体余你佳使侧侵保俯倒倾偏停像充先光免入全公共关其典内再写冰冲决准减凯出击刀分切则创初判利到制刻削前剖剩剪力功加务动势化升单博占卡即厅原发取受叠口古只可台右号合同名后向君否启吸员命喜器噪四回国图在地场址坠坦垂型域基塞境处备复夏外多大天失头夺奥女好如始威子字存学安完定实审害家宽察对导封射小尔尘尚尼局层屏展山巫差己已布师帕带帧常平并幽序底度座康廊延建开弈式引弗弥弹强归当形影待很得循德心快态性总恢恭悬意戏成我或战房所手才打扣执找技抗折抢拉拖招择拳持指按挡换据掌接控提握携撒操攒收改攻放效敌教数整文斗断斯新方施旋族无日时昂昆明昏昕是昵显普景暗曜曝更最有服期木未末本术机权杉束来果某染查柱栅标校样核格桥桩梨楚模次欢正此步殊段每比气永汰法泽洞活测浮海消淘淡混渲游源溢满火灯灰灵灼点烧烬热焉焰照爆特状狙独狮猎猜率王玩环现球理生用画界留疫白的皇目直相盾真眼瞳知石破砸确碎示神禁离私积称移程稚穹空穿窗立竞童端第等管系索累红级纯纹线组终经结绘统继续缝置者耐耗联背胜能脉腿自至航色若获菜营落蚀血行衣补表衰被裁裂西见观规视觉角解触言计认记设识误请诺负贤败费赛赢起越足跃跌距跨路跳身轨转轰载辨达过迎运返进连迟迷追退选透逐递通速造逼遮部酒醒释重量金钮铜铭锁错锚键锯镜镰长门闪闭间队阵阶降限院除陷隐隔障零需震霍青静非面音顶项顺须领额风飞首驻验高麻黑默鼠鼬齿龙「」『』");
    Builder.AddText("行动阶段出拳回合层第目标锁定思考中胜利战败返回主菜单普攻跳跃攒气下坠破裁决全员结果揭晓平局获得行动权落败侧写已透视新手教程完成");
    Builder.AddText("遐蝶黄金裔死亡侍女哀悼之镰冥息灼域死龙吐息昔涟翁法罗斯记忆之诗岁影晶箭岁时凝滞千冶刃星核猎手无尽剑刃倏忽恩赐地狱变银狼以太骇客系统宕机以太覆写全息骇入阿哈欢愉星神假面戏师欢愉剧场愚者之镜的玩笑知更鸟晴歌天环歌姬同谐协奏展翼天环协奏缚音真珠石心十人深海明珠珠光护盾深海永冻牢寰宇群星绯英仙舟剑客绯樱孤刃绯樱一闪绯刃镇岳冥龙王终焉死龙星穹群像");
    Builder.AddText("决斗终结胜者历经回合再来一局更换角色击落至层");
    Builder.AddText("星核与云骁仙舟联盟风堇昏光庭院天空半神虹光缚影晴空无尘结界镜流罗浮剑首寒月转魄月影剑心寒月孤锋霜月隐锋飞霄天击将军大捷巡猎洞察风域斧刃追击丹恒饮月持明龙尊苍龙傲睨瞬华龙枪裁决显形持续");
    Builder.AddText("洛天依流光协奏演唱会舞台骨骼驱动序列曲目霜雪千年广寒宫桃源恋歌花月成双千里邀月牵丝戏");
    ImVector<ImWchar> BuiltRanges;
    Builder.BuildRanges(&BuiltRanges);
    FontGlyphRanges.assign(BuiltRanges.Data, BuiltRanges.Data + BuiltRanges.Size);

    // Full CJK range for body & small fonts so dynamic scene/song/UI names never show '?'
    ImFontGlyphRangesBuilder FullBuilder;
    FullBuilder.AddRanges(IO.Fonts->GetGlyphRangesChineseFull());
    FullBuilder.AddText("°，×±·—“”•…←↑→↓◆◇●○★☆▲▼■□、。！？：；（）；【】《》「」『』");
    ImVector<ImWchar> FullBuiltRanges;
    FullBuilder.BuildRanges(&FullBuiltRanges);
    FullCjkGlyphRanges.assign(FullBuiltRanges.Data, FullBuiltRanges.Data + FullBuiltRanges.Size);

    const float Scale = std::clamp(DpiScale, 0.75f, 3.0f);
    const float BodyPx = std::round(17.0f * Scale);
    const float TitlePx = std::round(30.0f * Scale);
    const float SmallPx = std::round(14.0f * Scale);

    const char* FontCandidates[] = {
#ifdef _WIN32
        "C:/Windows/Fonts/NotoSansSC-VF.ttf",
        "C:/Windows/Fonts/Noto Sans SC (TrueType).otf",
        "C:/Windows/Fonts/msyh.ttc",
        "C:/Windows/Fonts/simhei.ttf"
#else
        "/usr/share/fonts/opentype/noto/NotoSansCJK-Regular.ttc",
        "/usr/share/fonts/noto-cjk/NotoSansCJK-Regular.ttc",
        "/usr/share/fonts/truetype/wqy/wqy-microhei.ttc",
        "/usr/share/fonts/truetype/dejavu/DejaVuSans.ttf"
#endif
    };

    const char* SelectedFont = nullptr;
    for (const char* Path : FontCandidates)
    {
        if (std::filesystem::exists(Path))
        {
            SelectedFont = Path;
            break;
        }
    }

    if (SelectedFont)
    {
        const ImWchar* FullRanges = reinterpret_cast<const ImWchar*>(FullCjkGlyphRanges.data());
        const ImWchar* TitleRanges = reinterpret_cast<const ImWchar*>(FontGlyphRanges.data());
        BodyFont = IO.Fonts->AddFontFromFileTTF(SelectedFont, BodyPx, nullptr, FullRanges);
        TitleFont = IO.Fonts->AddFontFromFileTTF(SelectedFont, TitlePx, nullptr, TitleRanges);
        SmallFont = IO.Fonts->AddFontFromFileTTF(SelectedFont, SmallPx, nullptr, FullRanges);
        UNICORN_LOG(LogTemp, Display, "UIOverlayPass 已加载中文字体: %s (Body=%.0fpx, Title=%.0fpx, DPI=%.2fx, FullCJK)",
            SelectedFont, BodyPx, TitlePx, Scale);
    }

    const float DisplayPx = std::round(34.0f * Scale);
    const float NumeralPx = std::round(46.0f * Scale);
    const char* SerifCandidates[] = {
#ifdef _WIN32
        "C:/Windows/Fonts/NotoSerifSC-VF.ttf",
        "C:/Windows/Fonts/STZHONGS.TTF",
        "C:/Windows/Fonts/STSONG.TTF",
        "C:/Windows/Fonts/simsun.ttc"
#else
        nullptr
#endif
    };
    const char* SelectedSerif = nullptr;
    for (const char* Path : SerifCandidates)
    {
        if (Path && std::filesystem::exists(Path))
        {
            SelectedSerif = Path;
            break;
        }
    }
    if (SelectedSerif)
    {
        static const ImWchar AsciiRanges[] = { 0x0020, 0x007E, 0 };
        const ImWchar* Ranges = reinterpret_cast<const ImWchar*>(FontGlyphRanges.data());
        DisplayFont = IO.Fonts->AddFontFromFileTTF(SelectedSerif, DisplayPx, nullptr, Ranges);
        NumeralFont = IO.Fonts->AddFontFromFileTTF(SelectedSerif, NumeralPx, nullptr, AsciiRanges);
        UNICORN_LOG(LogTemp, Display, "UIOverlayPass 已加载衬线显示字体: %s (Display=%.0fpx, Numeral=%.0fpx)",
            SelectedSerif, DisplayPx, NumeralPx);
    }
    if (!BodyFont)
    {
        BodyFont = IO.Fonts->AddFontDefault();
        TitleFont = BodyFont;
        SmallFont = BodyFont;
        UNICORN_LOG(LogTemp, Warning, "UIOverlayPass 未找到中文字体，回退默认字体");
    }
    if (!DisplayFont) DisplayFont = TitleFont;
    if (!NumeralFont) NumeralFont = TitleFont;
}

bool FUIOverlayPass::Initialize(SDL_Window* Window, FDynamicRHI& RHI, EPixelFormat OutputFormat, float DpiScale)
{
    if (bInitialized || !Window) return bInitialized;
    void *InstPtr = nullptr, *PdPtr = nullptr, *DevPtr = nullptr, *Gipa = nullptr, *Gdpa = nullptr;
    if (!RHI.GetNativeVulkanHandles(InstPtr, PdPtr, DevPtr, Gipa, Gdpa))
    {
        return false;
    }
    void* QueuePtr = nullptr;
    uint32 QueueFamily = 0;
    if (!RHI.GetNativeVulkanQueue(QueuePtr, QueueFamily))
    {
        UNICORN_LOG(LogTemp, Error, "UIOverlayPass 获取原生 Vulkan GraphicsQueue 失败");
        return false;
    }

    OwnerRHI = &RHI;
    CachedDpiScale = std::clamp(DpiScale, 0.75f, 3.0f);
    VkInstance Inst = static_cast<VkInstance>(InstPtr);
    VkPhysicalDevice Pd = static_cast<VkPhysicalDevice>(PdPtr);
    VkDevice Dev = static_cast<VkDevice>(DevPtr);
    VkQueue Queue = static_cast<VkQueue>(QueuePtr);
    Device = Dev;

    VkDescriptorPoolSize PoolSizes[] = {
        { VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER, 64 }
    };
    VkDescriptorPoolCreateInfo PInfo{};
    PInfo.sType = VK_STRUCTURE_TYPE_DESCRIPTOR_POOL_CREATE_INFO;
    PInfo.flags = VK_DESCRIPTOR_POOL_CREATE_FREE_DESCRIPTOR_SET_BIT;
    PInfo.maxSets = 64;
    PInfo.poolSizeCount = 1;
    PInfo.pPoolSizes = PoolSizes;
    VkDescriptorPool Pool = VK_NULL_HANDLE;
    if (vkCreateDescriptorPool(Dev, &PInfo, nullptr, &Pool) != VK_SUCCESS)
    {
        return false;
    }
    DescriptorPool = Pool;

    IMGUI_CHECKVERSION();
    ImGui::CreateContext();
    ImGuiIO& IO = ImGui::GetIO();
    IO.ConfigFlags |= ImGuiConfigFlags_NavEnableKeyboard;
    IO.IniFilename = nullptr;
    bTargetIsSRGB = IsSRGBFormat(OutputFormat);
    ApplyDarkGoldCyanTheme(CachedDpiScale, bTargetIsSRGB);
    LoadChineseFonts(CachedDpiScale);

    ImGui_ImplVulkan_LoadFunctions([](const char* FnName, void* User) -> PFN_vkVoidFunction {
        return vkGetInstanceProcAddr(static_cast<VkInstance>(User), FnName);
    }, Inst);

    if (!ImGui_ImplSDL2_InitForVulkan(Window))
    {
        Shutdown();
        return false;
    }

    ImGui_ImplVulkan_InitInfo Init{};
    Init.Instance = Inst;
    Init.PhysicalDevice = Pd;
    Init.Device = Dev;
    Init.QueueFamily = QueueFamily;
    Init.Queue = Queue;
    Init.DescriptorPool = Pool;
    Init.MinImageCount = 2;
    Init.ImageCount = 3;
    Init.MSAASamples = VK_SAMPLE_COUNT_1_BIT;
    Init.UseDynamicRendering = true;
    Init.PipelineRenderingCreateInfo.sType = VK_STRUCTURE_TYPE_PIPELINE_RENDERING_CREATE_INFO_KHR;
    Init.PipelineRenderingCreateInfo.colorAttachmentCount = 1;
    VkFormat ColorFmt = ToVkHudFormat(OutputFormat);
    Init.PipelineRenderingCreateInfo.pColorAttachmentFormats = &ColorFmt;
    Init.CheckVkResultFn = CheckUiVkResult;
    if (!ImGui_ImplVulkan_Init(&Init))
    {
        Shutdown();
        return false;
    }

    bInitialized = true;
    return true;
}

FUITextureHandle FUIOverlayPass::LoadTextureFromFile(const FString& FilePath, bool bSRGB)
{
    FUITextureHandle Out;
    if (!bInitialized || !OwnerRHI || !Device) return Out;

    TSharedPtr<UTexture2D> Img = FTextureImporter::LoadTextureRGBA8(FilePath, bSRGB);
    if (!Img || Img->Width == 0 || Img->Height == 0 || Img->PixelsRGBA8.empty())
    {
        UNICORN_LOG(LogTemp, Warning, "UIOverlayPass 加载纹理失败: %s", FilePath.c_str());
        return Out;
    }

    FRHITextureDesc Desc;
    Desc.Width = Img->Width;
    Desc.Height = Img->Height;
    Desc.Depth = 1;
    Desc.MipLevels = 1;
    Desc.Format = bSRGB ? EPixelFormat::R8G8B8A8_SRGB : EPixelFormat::R8G8B8A8_UNORM;
    Desc.Usage = ETextureUsageFlags::Sampled | ETextureUsageFlags::TransferDst;
    Desc.DebugName = "UI_Tex_" + std::filesystem::path(FilePath).filename().string();

    FRHITextureRef Tex = OwnerRHI->CreateTexture2D(
        Desc, Img->PixelsRGBA8.data(), static_cast<uint64>(Img->PixelsRGBA8.size()));
    if (!Tex) return Out;

    void* ViewPtr = nullptr;
    if (!OwnerRHI->GetNativeVulkanTextureView(Tex, ViewPtr) || !ViewPtr) return Out;

    VkDevice Dev = static_cast<VkDevice>(Device);
    VkSamplerCreateInfo SampInfo{};
    SampInfo.sType = VK_STRUCTURE_TYPE_SAMPLER_CREATE_INFO;
    SampInfo.magFilter = VK_FILTER_LINEAR;
    SampInfo.minFilter = VK_FILTER_LINEAR;
    SampInfo.mipmapMode = VK_SAMPLER_MIPMAP_MODE_LINEAR;
    SampInfo.addressModeU = VK_SAMPLER_ADDRESS_MODE_CLAMP_TO_EDGE;
    SampInfo.addressModeV = VK_SAMPLER_ADDRESS_MODE_CLAMP_TO_EDGE;
    SampInfo.addressModeW = VK_SAMPLER_ADDRESS_MODE_CLAMP_TO_EDGE;
    VkSampler Samp = VK_NULL_HANDLE;
    if (vkCreateSampler(Dev, &SampInfo, nullptr, &Samp) != VK_SUCCESS)
    {
        return Out;
    }

    VkDescriptorSet Ds = ImGui_ImplVulkan_AddTexture(
        Samp, static_cast<VkImageView>(ViewPtr), VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL);
    if (Ds == VK_NULL_HANDLE)
    {
        vkDestroySampler(Dev, Samp, nullptr);
        return Out;
    }

    FLoadedUITexture Entry;
    Entry.Texture = Tex;
    Entry.Sampler = Samp;
    Entry.DescSet = Ds;
    LoadedTextures.push_back(std::move(Entry));

    Out.ImGuiTexId = Ds;
    Out.Width = Img->Width;
    Out.Height = Img->Height;
    return Out;
}

void FUIOverlayPass::Shutdown()
{
    if (OwnerRHI)
    {
        OwnerRHI->WaitIdle();
    }
    VkDevice Dev = static_cast<VkDevice>(Device);
    if (bInitialized)
    {
        for (auto& E : LoadedTextures)
        {
            if (E.DescSet)
            {
                ImGui_ImplVulkan_RemoveTexture(static_cast<VkDescriptorSet>(E.DescSet));
                E.DescSet = nullptr;
            }
            if (E.Sampler && Dev)
            {
                vkDestroySampler(Dev, static_cast<VkSampler>(E.Sampler), nullptr);
                E.Sampler = nullptr;
            }
            E.Texture.reset();
        }
        LoadedTextures.clear();

        ImGui_ImplVulkan_Shutdown();
        ImGui_ImplSDL2_Shutdown();
        ImGui::DestroyContext();
        bInitialized = false;
    }
    if (DescriptorPool && Dev)
    {
        vkDestroyDescriptorPool(Dev, static_cast<VkDescriptorPool>(DescriptorPool), nullptr);
    }
    DescriptorPool = nullptr;
    Device = nullptr;
    OwnerRHI = nullptr;
    BodyFont = nullptr;
    TitleFont = nullptr;
    SmallFont = nullptr;
    DisplayFont = nullptr;
    NumeralFont = nullptr;
}

bool FUIOverlayPass::ProcessEvent(const SDL_Event& Ev)
{
    if (!bInitialized) return false;
    ImGui_ImplSDL2_ProcessEvent(&Ev);
    return ImGui::GetIO().WantCaptureMouse || ImGui::GetIO().WantCaptureKeyboard;
}

void FUIOverlayPass::BeginFrame()
{
    if (!bInitialized) return;
    ImGui_ImplVulkan_NewFrame();
    ImGui_ImplSDL2_NewFrame();
    ImGui::NewFrame();
}

bool FUIOverlayPass::ProjectWorldToScreen(
    const FVector& WorldPos,
    const FMatrix& ViewProj,
    const FIntPoint& ViewportSize,
    FVector2D& OutScreenPos)
{
    const float* M = ViewProj.Data();
    const float Cx = M[0] * WorldPos.X + M[4] * WorldPos.Y + M[8]  * WorldPos.Z + M[12];
    const float Cy = M[1] * WorldPos.X + M[5] * WorldPos.Y + M[9]  * WorldPos.Z + M[13];
    const float Cw = M[3] * WorldPos.X + M[7] * WorldPos.Y + M[11] * WorldPos.Z + M[15];
    if (Cw <= 1e-4f) return false;
    const float NdcX = Cx / Cw;
    const float NdcY = Cy / Cw;
    if (NdcX < -1.1f || NdcX > 1.1f || NdcY < -1.1f || NdcY > 1.1f) return false;
    OutScreenPos.X = (NdcX * 0.5f + 0.5f) * static_cast<float>(ViewportSize.X);
    OutScreenPos.Y = (0.5f + NdcY * 0.5f) * static_cast<float>(ViewportSize.Y);
    return true;
}

void FUIOverlayPass::RenderCustom(const FCustomDrawFn& DrawFn, const FMatrix& ViewProj, const FIntPoint& ViewportSize)
{
    if (!bInitialized || !DrawFn) return;
    DrawFn(ViewProj, ViewportSize);
}

void FUIOverlayPass::Render(FGameHudState& State, const FMatrix& ViewProj, const FIntPoint& ViewportSize)
{
    if (!bInitialized || State.ScreenMode == EGameScreenMode::Hidden) return;

    const float W = static_cast<float>(std::max(1, ViewportSize.X));
    const float H = static_cast<float>(std::max(1, ViewportSize.Y));

    if (State.ScreenMode == EGameScreenMode::MainMenu || State.ScreenMode == EGameScreenMode::Lobby)
    {
        ImGui::SetNextWindowPos(ImVec2(W * 0.5f, H * 0.5f), ImGuiCond_Always, ImVec2(0.5f, 0.5f));
        ImGui::SetNextWindowSize(ImVec2(380.0f, 240.0f), ImGuiCond_Always);
        ImGui::Begin("##MainMenu", nullptr, ImGuiWindowFlags_NoTitleBar | ImGuiWindowFlags_NoResize);
        ImGui::TextColored(ImVec4(0.92f, 0.74f, 0.30f, 1.0f), "%s", State.Title.c_str());
        ImGui::TextDisabled("%s", State.Subtitle.c_str());
        if (!State.RoomCode.empty())
        {
            ImGui::Separator();
            ImGui::Text("Room: %s", State.RoomCode.c_str());
        }
        ImGui::Spacing();
        if (ImGui::Button("Start Match", ImVec2(-1.0f, 40.0f))) State.bPendingStartMatch = true;
        ImGui::End();
        return;
    }

    if (State.ScreenMode == EGameScreenMode::Result)
    {
        ImGui::SetNextWindowPos(ImVec2(W * 0.5f, H * 0.5f), ImGuiCond_Always, ImVec2(0.5f, 0.5f));
        ImGui::SetNextWindowSize(ImVec2(360.0f, 180.0f), ImGuiCond_Always);
        ImGui::Begin("##Result", nullptr, ImGuiWindowFlags_NoTitleBar | ImGuiWindowFlags_NoResize);
        ImGui::TextColored(ImVec4(0.95f, 0.78f, 0.28f, 1.0f), "%s", State.MatchResultBanner.c_str());
        ImGui::Spacing();
        if (ImGui::Button("Return to Menu", ImVec2(-1.0f, 36.0f))) State.bPendingReturnMenu = true;
        ImGui::End();
        return;
    }

    ImDrawList* Draw = ImGui::GetBackgroundDrawList();
    for (const auto& Ch : State.Characters)
    {
        if (Ch.bHidden) continue;
        FVector2D Pos;
        if (!ProjectWorldToScreen(Ch.WorldHeadPos, ViewProj, ViewportSize, Pos)) continue;
        const float BarW = 92.0f;
        const float BarH = 8.0f;
        const ImVec2 TL(Pos.X - BarW * 0.5f, Pos.Y - 22.0f);
        const ImVec2 BR(Pos.X + BarW * 0.5f, Pos.Y - 22.0f + BarH);
        const float HpFrac = std::clamp(static_cast<float>(Ch.HP) / static_cast<float>(std::max(1, Ch.MaxHP)), 0.0f, 1.0f);
        const ImU32 FillCol = Ch.bIsAlly ? IM_COL32(60, 200, 220, 235) : IM_COL32(220, 80, 68, 235);
        Draw->AddRectFilled(TL, BR, IM_COL32(12, 16, 22, 210), 2.0f);
        Draw->AddRectFilled(TL, ImVec2(TL.x + BarW * HpFrac, BR.y), FillCol, 2.0f);
        Draw->AddRect(TL, BR, IM_COL32(195, 152, 65, 220), 2.0f);
        for (int s = 0; s < Ch.MaxSP; ++s)
        {
            const ImVec2 SC(TL.x + 6.0f + s * 11.0f, BR.y + 6.0f);
            Draw->AddCircleFilled(SC, 4.0f, (s < Ch.SP) ? IM_COL32(245, 200, 75, 255) : IM_COL32(45, 50, 62, 200));
        }
        Draw->AddText(ImVec2(TL.x, TL.y - 16.0f), IM_COL32(235, 240, 248, 255), Ch.DisplayName.c_str());
    }

    ImGui::SetNextWindowPos(ImVec2(W - 148.0f, 16.0f), ImGuiCond_Always);
    ImGui::SetNextWindowSize(ImVec2(132.0f, 228.0f), ImGuiCond_Always);
    ImGui::Begin("##TierMinimap", nullptr, ImGuiWindowFlags_NoTitleBar | ImGuiWindowFlags_NoResize);
    ImGui::TextColored(ImVec4(0.92f, 0.74f, 0.30f, 1.0f), "Tiers R%d", State.ActiveRound);
    for (int Tier = 3; Tier >= 0; --Tier)
    {
        char Label[32]{};
        std::snprintf(Label, sizeof(Label), "T%d", Tier + 1);
        const bool bActive = (State.FocusedTier == Tier);
        if (bActive) ImGui::PushStyleColor(ImGuiCol_Button, ImVec4(0.74f, 0.56f, 0.20f, 0.90f));
        if (ImGui::Button(Label, ImVec2(-1.0f, 40.0f)))
        {
            State.PendingTierClick = Tier;
        }
        if (bActive) ImGui::PopStyleColor();
        const ImVec2 RMin = ImGui::GetItemRectMin();
        const ImVec2 RMax = ImGui::GetItemRectMax();
        for (const auto& Pin : State.MinimapPins)
        {
            if (Pin.Tier != Tier) continue;
            const float Px = RMin.x + 28.0f + std::clamp(Pin.NormalizedX, 0.0f, 1.0f) * (RMax.x - RMin.x - 40.0f);
            const float Py = (RMin.y + RMax.y) * 0.5f;
            Draw->AddCircleFilled(ImVec2(Px, Py), 5.0f,
                Pin.bIsAlly ? IM_COL32(60, 215, 235, 255) : IM_COL32(235, 85, 70, 255));
        }
    }
    ImGui::End();

    if (State.BlindRpsCountdownSec >= 0.0f)
    {
        ImGui::SetNextWindowPos(ImVec2(W * 0.5f, 48.0f), ImGuiCond_Always, ImVec2(0.5f, 0.0f));
        ImGui::SetNextWindowSize(ImVec2(260.0f, 76.0f), ImGuiCond_Always);
        ImGui::Begin("##RpsTimer", nullptr, ImGuiWindowFlags_NoTitleBar | ImGuiWindowFlags_NoResize);
        ImGui::TextColored(ImVec4(0.32f, 0.85f, 0.95f, 1.0f), "Blind RPS: %.1fs", State.BlindRpsCountdownSec);
        if (ImGui::Button("Confirm Choice", ImVec2(-1.0f, 28.0f))) State.bPendingConfirmRps = true;
        ImGui::End();
    }

    if (!State.SkillSlots.empty())
    {
        const float BarWidth = std::max(280.0f, static_cast<float>(State.SkillSlots.size()) * 144.0f + 24.0f);
        ImGui::SetNextWindowPos(ImVec2(W * 0.5f, H - 18.0f), ImGuiCond_Always, ImVec2(0.5f, 1.0f));
        ImGui::SetNextWindowSize(ImVec2(BarWidth, 68.0f), ImGuiCond_Always);
        ImGui::Begin("##ActionBar", nullptr, ImGuiWindowFlags_NoTitleBar | ImGuiWindowFlags_NoResize);
        for (size_t i = 0; i < State.SkillSlots.size(); ++i)
        {
            const auto& Sk = State.SkillSlots[i];
            if (i > 0) ImGui::SameLine();
            ImGui::BeginDisabled(!Sk.bEnabled);
            char BtnText[96]{};
            std::snprintf(BtnText, sizeof(BtnText), "[%s] %s (%d)", Sk.HotkeyLabel.c_str(), Sk.SkillName.c_str(), Sk.SPCost);
            if (ImGui::Button(BtnText, ImVec2(132.0f, 44.0f)))
            {
                State.PendingSkillClick = static_cast<int32>(i);
            }
            ImGui::EndDisabled();
            if (!Sk.bEnabled && !Sk.DisabledReason.empty() && ImGui::IsItemHovered(ImGuiHoveredFlags_AllowWhenDisabled))
            {
                ImGui::SetTooltip("%s", Sk.DisabledReason.c_str());
            }
        }
        ImGui::End();
    }

    if (!State.BattleLog.empty())
    {
        ImGui::SetNextWindowPos(ImVec2(16.0f, H - 16.0f), ImGuiCond_Always, ImVec2(0.0f, 1.0f));
        ImGui::SetNextWindowSize(ImVec2(300.0f, 130.0f), ImGuiCond_Always);
        ImGui::Begin("##BattleLog", nullptr, ImGuiWindowFlags_NoTitleBar | ImGuiWindowFlags_NoResize);
        const size_t Start = (State.BattleLog.size() > 6) ? (State.BattleLog.size() - 6) : 0;
        for (size_t i = Start; i < State.BattleLog.size(); ++i)
        {
            ImGui::TextWrapped("%s", State.BattleLog[i].c_str());
        }
        ImGui::End();
    }
}

FUIOverlayPass::FUIDrawSnapshotRef FUIOverlayPass::EndFrameCaptureSnapshot()
{
    if (!bInitialized) return nullptr;
    ImGui::Render();
    return std::static_pointer_cast<const void>(CloneImDrawData(ImGui::GetDrawData()));
}

void FUIOverlayPass::EnqueueSnapshot(FRDGBuilder& Builder, FRDGTextureHandle TargetHandle, const FIntPoint& ViewportSize, const FUIDrawSnapshotRef& Snapshot)
{
    auto DrawSnap = std::static_pointer_cast<const FHudDrawSnapshot>(Snapshot);
    if (!DrawSnap) return;

    Builder.AddPass("RuntimeUIOverlayPass", {}, { { TargetHandle, ERHIAccess::RTV } },
        [TargetHandle, ViewportSize, DrawSnap](FRDGPassExecuteContext& Ctx)
    {
        FRHIRenderingInfo Info;
        Info.RenderArea = ViewportSize;
        Info.ColorAttachments = {
            { Ctx.GetTexture(TargetHandle), ELoadOp::Load, EStoreOp::Store, FLinearColor(0, 0, 0, 1) }
        };
        Ctx.RHICmdList.BeginRendering(Info);
        Ctx.RHICmdList.ExecuteCustomNative([DrawSnap](void* NativeCmd) {
            ImGui_ImplVulkan_RenderDrawData(const_cast<ImDrawData*>(&DrawSnap->DrawData), static_cast<VkCommandBuffer>(NativeCmd));
        });
        Ctx.RHICmdList.EndRendering();
    });
}

void FUIOverlayPass::EndFrameAndEnqueue(FRDGBuilder& Builder, FRDGTextureHandle TargetHandle, const FIntPoint& ViewportSize)
{
    EnqueueSnapshot(Builder, TargetHandle, ViewportSize, EndFrameCaptureSnapshot());
}
