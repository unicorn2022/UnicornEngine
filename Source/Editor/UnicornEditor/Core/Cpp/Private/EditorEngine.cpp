#include "EditorEngine.h"
#include "EditorUiStyle.h"
#include "EditorUiWidgets.h"
#include "HAL/TaskGraph.h"
#include "AssetImporter.h"
#include "Localization/LocalizationManager.h"
#include "Misc/Paths.h"
#include "Profiling/ThreadTimelineProfiler.h"

#include <SDL.h>
#include <SDL_vulkan.h>
#include <imgui.h>
#include <imgui_internal.h>
#include <imgui_impl_sdl2.h>
#include <imgui_impl_vulkan.h>
#include <volk.h>

#ifdef _WIN32
#include <windows.h>
#include <commdlg.h>
#pragma comment(lib, "Comdlg32.lib")
#else
#include <cstdio>
#include <unistd.h>
#include <sys/wait.h>
#include <fcntl.h>
#endif

namespace
{
#ifdef _WIN32
    std::wstring Utf8ToWide(const FString& Utf8)
    {
        if (Utf8.empty()) return L"";
        const int Len = MultiByteToWideChar(CP_UTF8, 0, Utf8.c_str(), static_cast<int>(Utf8.size()), nullptr, 0);
        if (Len <= 0) return L"";
        std::wstring Wide(static_cast<size_t>(Len), L'\0');
        MultiByteToWideChar(CP_UTF8, 0, Utf8.c_str(), static_cast<int>(Utf8.size()), Wide.data(), Len);
        return Wide;
    }

    FString WideToUtf8(const std::wstring& Wide)
    {
        if (Wide.empty()) return "";
        const int Len = WideCharToMultiByte(CP_UTF8, 0, Wide.c_str(), static_cast<int>(Wide.size()), nullptr, 0, nullptr, nullptr);
        if (Len <= 0) return "";
        FString Out(static_cast<size_t>(Len), '\0');
        WideCharToMultiByte(CP_UTF8, 0, Wide.c_str(), static_cast<int>(Wide.size()), Out.data(), Len, nullptr, nullptr);
        return Out;
    }

    bool ShowOpenFileDialog(const wchar_t* Filter, const FString& InitialDir, FString& OutPath)
    {
        const std::filesystem::path SavedCwd = std::filesystem::current_path();
        wchar_t FileBuf[MAX_PATH]{};
        const std::wstring InitWide = Utf8ToWide(InitialDir);

        OPENFILENAMEW Ofn{};
        Ofn.lStructSize = sizeof(Ofn);
        Ofn.lpstrFilter = Filter;
        Ofn.lpstrFile = FileBuf;
        Ofn.nMaxFile = MAX_PATH;
        Ofn.lpstrInitialDir = InitWide.empty() ? nullptr : InitWide.c_str();
        Ofn.Flags = OFN_FILEMUSTEXIST | OFN_PATHMUSTEXIST | OFN_NOCHANGEDIR;

        const bool bOk = (GetOpenFileNameW(&Ofn) != FALSE);
        std::error_code EC;
        std::filesystem::current_path(SavedCwd, EC);
        if (bOk)
        {
            OutPath = std::filesystem::path(WideToUtf8(FileBuf)).generic_string();
        }
        return bOk;
    }

    bool ShowSaveFileDialog(const wchar_t* Filter, const wchar_t* DefaultExt, const FString& InitialDir, const FString& DefaultName, FString& OutPath)
    {
        const std::filesystem::path SavedCwd = std::filesystem::current_path();
        wchar_t FileBuf[MAX_PATH]{};
        const std::wstring NameWide = Utf8ToWide(DefaultName);
        if (!NameWide.empty() && NameWide.size() < MAX_PATH)
        {
            std::memcpy(FileBuf, NameWide.c_str(), NameWide.size() * sizeof(wchar_t));
        }
        const std::wstring InitWide = Utf8ToWide(InitialDir);

        OPENFILENAMEW Ofn{};
        Ofn.lStructSize = sizeof(Ofn);
        Ofn.lpstrFilter = Filter;
        Ofn.lpstrDefExt = DefaultExt;
        Ofn.lpstrFile = FileBuf;
        Ofn.nMaxFile = MAX_PATH;
        Ofn.lpstrInitialDir = InitWide.empty() ? nullptr : InitWide.c_str();
        Ofn.Flags = OFN_OVERWRITEPROMPT | OFN_PATHMUSTEXIST | OFN_NOCHANGEDIR;

        const bool bOk = (GetSaveFileNameW(&Ofn) != FALSE);
        std::error_code EC;
        std::filesystem::current_path(SavedCwd, EC);
        if (bOk)
        {
            OutPath = std::filesystem::path(WideToUtf8(FileBuf)).generic_string();
        }
        return bOk;
    }
#else
    bool RunZenityFileDialog(const TArray<FString>& Args, FString& OutPath)
    {
        int PipeFds[2]{ -1, -1 };
        if (::pipe(PipeFds) != 0) return false;

        const pid_t Pid = ::fork();
        if (Pid < 0)
        {
            ::close(PipeFds[0]);
            ::close(PipeFds[1]);
            return false;
        }
        if (Pid == 0)
        {
            ::close(PipeFds[0]);
            ::dup2(PipeFds[1], STDOUT_FILENO);
            ::close(PipeFds[1]);
            const int DevNull = ::open("/dev/null", O_WRONLY);
            if (DevNull >= 0)
            {
                ::dup2(DevNull, STDERR_FILENO);
                ::close(DevNull);
            }
            TArray<char*> Argv;
            Argv.reserve(Args.size() + 2);
            Argv.push_back(const_cast<char*>("zenity"));
            for (const auto& A : Args)
            {
                Argv.push_back(const_cast<char*>(A.c_str()));
            }
            Argv.push_back(nullptr);
            ::execvp("zenity", Argv.data());
            ::_exit(127);
        }

        ::close(PipeFds[1]);
        char Buf[4096]{};
        FString Result;
        ssize_t N = 0;
        while ((N = ::read(PipeFds[0], Buf, sizeof(Buf))) > 0)
        {
            Result.append(Buf, static_cast<size_t>(N));
        }
        ::close(PipeFds[0]);

        int Status = 0;
        if (::waitpid(Pid, &Status, 0) < 0) return false;
        const bool bExitedOk = WIFEXITED(Status) && (WEXITSTATUS(Status) == 0);
        while (!Result.empty() && (Result.back() == '\n' || Result.back() == '\r'))
        {
            Result.pop_back();
        }
        if (bExitedOk && !Result.empty())
        {
            OutPath = std::filesystem::path(Result).generic_string();
            return true;
        }
        return false;
    }
#endif

    struct FImDrawDataSnapshot
    {
        ImDrawData DrawData;
        TArray<ImDrawList*> OwnedLists;
        TArray<ImDrawList*> RawPtrs;

        ~FImDrawDataSnapshot()
        {
            // Detach borrowed RawPtrs buffer before ImDrawData's ImVector destructor runs
            DrawData.CmdLists.Data = nullptr;
            DrawData.CmdLists.Size = 0;
            DrawData.CmdLists.Capacity = 0;
            for (ImDrawList* DL : OwnedLists)
            {
                IM_DELETE(DL);
            }
        }
    };

    TSharedPtr<FImDrawDataSnapshot> CloneDrawData(ImDrawData* Src)
    {
        if (!Src || !Src->Valid) return nullptr;
        auto Snap = std::make_shared<FImDrawDataSnapshot>();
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
        // Fix B8G8R8A8_SRGB swapchain double-gamma washout uniformly for all ImGui colors & custom IM_COL32
        EditorUI::ConvertImDrawDataSRGBToLinear(&Snap->DrawData);
        return Snap;
    }

    static void CheckVkResult(VkResult Err)
    {
        if (Err != VK_SUCCESS)
        {
            UNICORN_LOG(LogVulkanRHI, Error, "ImGui Vulkan 错误: VkResult=%d", static_cast<int>(Err));
        }
    }

    void ClearConsole()
    {
#ifdef _WIN32
        std::fflush(stdout);
        std::fflush(stderr);
        HANDLE HOut = GetStdHandle(STD_OUTPUT_HANDLE);
        if (HOut != INVALID_HANDLE_VALUE)
        {
            CONSOLE_SCREEN_BUFFER_INFO Csbi{};
            if (GetConsoleScreenBufferInfo(HOut, &Csbi))
            {
                const DWORD CellCount = static_cast<DWORD>(Csbi.dwSize.X) * static_cast<DWORD>(Csbi.dwSize.Y);
                DWORD Written = 0;
                const COORD Home{ 0, 0 };
                FillConsoleOutputCharacterW(HOut, L' ', CellCount, Home, &Written);
                FillConsoleOutputAttribute(HOut, Csbi.wAttributes, CellCount, Home, &Written);
                SetConsoleCursorPosition(HOut, Home);
            }
        }
#else
        if (isatty(STDOUT_FILENO))
        {
            std::fputs("\033[2J\033[H", stdout);
            std::fflush(stdout);
        }
#endif
    }
}

bool UEditorEngine::OnPostInitialize()
{
    EditorWorld = ActiveWorld;
    if (const char* DumpUiEnv = std::getenv("UNICORN_DUMP_EDITOR_UI"))
    {
        bDumpEditorUI = (std::strcmp(DumpUiEnv, "1") == 0 || std::strcmp(DumpUiEnv, "true") == 0);
    }
    if (!InitImGui())
    {
        return false;
    }
    RecreateViewportRT(static_cast<uint32>(ViewportRTSize.X), static_cast<uint32>(ViewportRTSize.Y));
    // Default developer mode OFF so main editor shows real performance without profiler overhead
    FThreadTimelineProfiler::Get().SetEnabled(false);
    return ViewportRT != nullptr;
}

void UEditorEngine::OnPreShutdown()
{
    ClearPassSnapshots();
    PassSnapshotHook.reset();
    if (ActiveImportTask)
    {
        if (ActiveImportTask->Progress)
        {
            ActiveImportTask->Progress->RequestCancel();
        }
        if (ActiveImportTask->CoordinatorThread.joinable())
        {
            ActiveImportTask->CoordinatorThread.join();
        }
        ActiveImportTask.reset();
    }
    if (bInPIE)
    {
        ExitPIE();
    }
    ReleaseViewportRT();
    EditorCaptureRT.reset();
    bEditorCaptureRTInitialized = false;
    ShutdownImGui();
    EditorWorld.reset();
    PIEWorld.reset();
}

bool UEditorEngine::InitImGui()
{
    IMGUI_CHECKVERSION();
    ImGui::CreateContext();
    ImGuiIO& IO = ImGui::GetIO();
    IO.ConfigFlags |= ImGuiConfigFlags_NavEnableKeyboard;
    IO.ConfigFlags |= ImGuiConfigFlags_DockingEnable;
    IO.IniFilename = nullptr; // Keep deterministic default layout on startup

    const float DpiScale = GetWindowDpiScale();
    ApplyEditorTheme(DpiScale);

    // Build complete Simplified Chinese + localized UI glyph ranges
    static_assert(sizeof(ImWchar) == sizeof(uint16), "Expected 16-bit ImWchar for glyph range buffer");
    ImFontGlyphRangesBuilder Builder;
    Builder.AddRanges(IO.Fonts->GetGlyphRangesChineseSimplifiedCommon());
    const FString AllLocText = FLocalizationManager::Get().CollectAllLocalizedText();
    if (!AllLocText.empty())
    {
        Builder.AddText(AllLocText.c_str());
    }
    Builder.AddText(
        "°，×±·—“”•…←↑→↓◆、。一三上下不与世两个中临为主久乒乓于云产亮仅介从代令仰件任传估位低体何作使例供侧保信俯倍值偏停像光入全八公关内再写冲准凑几出击分切划列创初删到制刻前剔剖剪副力功加动化半单占卫历原参及双反发取变叠口只可史右叶合同名后向含启吸告呼命和响器噪四回围图圆在地场坐块型域基塔境增声处备复外多大天太失始子字存守完实宽密寸对导射将小尔尖尘尺局层屏属峰左差已带帧常幕平并序度庭延建开异式引弹强当形彩影径待循微心态性总恢悬情意成或所手扑执找技投折拓拟择持指按挡挥换据排探接控推提插搜摄摆播支放效散数整文斯新方旋无日时明星映显晕景晶暂曝最有朝未本机材条板析果染柔查栅标树样格框案械检植概槽模止此步段气水汇法泛波注活流测浓浮涅淡深混添渍渲湿源滑滞滤漏漫潮火灯点烬焦照片牌物特状独率环现玻球理璃生用由画界痕的皮盏盖盘直相看着瞬矢矩础硬示离私种科积称移程空立章端简算管簇类粒粗糙系素索紧级纲纹线组终经绑结绘统缓编缘缝缩网置耗联背能脚臂自至致航色节芒花范荐菲蒙蔽蕨融行补表被裁裂覆见视览角解触言计认设证试该详语误请读调败质贴资走超跃路跳轨转轮软轻载辅辉辐辑输辨边过运近进远迟追退选透通速遍道遮部配重量金针链销错锥键长闭间阈防阳阴阵阶降限除随集零雾需青静面顶预频颜风馈首驱验骨骼高默齐（），：打另成败逻辑掩盖链剔译拷贝瓶颈泳道背压恢复暂停录制缩放交接框锁定详情呈现算栅栏截断自动适应明细面顶实跨度辑");
    // Automatically collect all scene node names & animation sequence names
    if (EditorWorld)
    {
        for (const auto& N : EditorWorld->Nodes)
        {
            if (N && !N->Name.empty())
            {
                Builder.AddText(N->Name.c_str());
            }
        }
        if (!EditorWorld->AnimationSequence.Name.empty())
        {
            Builder.AddText(EditorWorld->AnimationSequence.Name.c_str());
        }
        for (const auto& SeqItem : EditorWorld->AnimationSequences)
        {
            if (!SeqItem.Name.empty())
            {
                Builder.AddText(SeqItem.Name.c_str());
            }
            for (const auto& Tr : SeqItem.Tracks)
            {
                if (!Tr.CachedNodeName.empty()) Builder.AddText(Tr.CachedNodeName.c_str());
            }
            for (const auto& Tr : SeqItem.SkeletalTracks)
            {
                if (!Tr.CachedNodeName.empty()) Builder.AddText(Tr.CachedNodeName.c_str());
            }
        }
        for (const auto& Tr : EditorWorld->AnimationSequence.Tracks)
        {
            if (!Tr.CachedNodeName.empty())
            {
                Builder.AddText(Tr.CachedNodeName.c_str());
            }
        }
        for (const auto& Tr : EditorWorld->AnimationSequence.SkeletalTracks)
        {
            if (!Tr.CachedNodeName.empty())
            {
                Builder.AddText(Tr.CachedNodeName.c_str());
            }
        }
    }
    Builder.AddText("动画状态机单片段序列骨添加骨骼轨道重置默认入口过渡规则强制待机行走奔跑倍速循环混合稳定播放删除未处于独立运行窗口已启动关闭停止失败切换新建共个极乐净土叮当乘风开心摇元气爵士舞台完整四层领域言灵博弈新手教程启动游戏竞技场窗口化全屏开发者模式瞬时持久化输入立即输出冻结抓取单帧恢复光栅计算传输缓冲别名未采样放大悬浮按开关实时采集中正在等待回读捕获锁定当前纹理●■◎结构化内容查看不起始项显示数总步长偏移仅有效无内部执行序号工作量级联阴影视锥剔除深度清除点光源面可见性阶段解析重建蒙皮上传绘制集群光照包围盒环境遮蔽时间空间复用降噪历史修正辐射度合成反射天空云半透明粒子公告板色调映射泛光提取模糊编辑器界面合成空调用派发数据拷贝次逐总体第线程组顶点数索引间接最大字节填充更新看展闭列还原□❐背面扫描块内全局回写裁切不透明操作");
    // Automatically collect all text from registered render stages and passes
    for (const auto& Slot : FRenderStageRegistry::Get().GetAllStageSlots())
    {
        Builder.AddText(Slot.DisplayName.ToString().c_str());
        auto AddPassText = [&](const FRenderPass* Pass)
        {
            if (!Pass) return;
            const auto& D = Pass->GetDesc();
            Builder.AddText(D.DisplayName.ToString().c_str());
            Builder.AddText(D.Category.ToString().c_str());
            Builder.AddText(D.BriefDescription.ToString().c_str());
            for (const auto& Pin : D.Inputs)
            {
                Builder.AddText(Pin.DisplayName.ToString().c_str());
                Builder.AddText(Pin.Description.ToString().c_str());
            }
            for (const auto& Pin : D.Outputs)
            {
                Builder.AddText(Pin.DisplayName.ToString().c_str());
                Builder.AddText(Pin.Description.ToString().c_str());
            }
            for (const auto& Res : D.PrivateResources)
            {
                Builder.AddText(Res.DisplayName.ToString().c_str());
            }
        };
        for (const auto& ImplName : Slot.AvailablePassTypeNames)
        {
            AddPassText(Pipeline.GetPassByTypeName(Slot.StageId, ImplName));
        }
        AddPassText(Pipeline.GetPassByTypeName(Slot.StageId, "NullRenderPass"));
    }
    ImVector<ImWchar> BuiltRanges;
    Builder.BuildRanges(&BuiltRanges);
    FontGlyphRanges.assign(BuiltRanges.Data, BuiltRanges.Data + BuiltRanges.Size);

    // Load Simplified Chinese font roles (Body / Heading / Monospace) with Suzu-style oversampling
    const float FontPx = std::round(15.5f * DpiScale);
    const float HeadingPx = std::round(16.5f * DpiScale);
    const float MonoPx = std::round(14.0f * DpiScale);
    ImFontConfig BodyCfg{};
    BodyCfg.OversampleH = 2;
    BodyCfg.OversampleV = 2;
    BodyCfg.PixelSnapH = true;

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
    const char* HeadingCandidates[] = {
#ifdef _WIN32
        "C:/Windows/Fonts/msyhbd.ttc",
        "C:/Windows/Fonts/seguisb.ttf"
#else
        "/usr/share/fonts/opentype/noto/NotoSansCJK-Bold.ttc",
        "/usr/share/fonts/truetype/dejavu/DejaVuSans-Bold.ttf"
#endif
    };
    const char* MonoCandidates[] = {
#ifdef _WIN32
        "C:/Windows/Fonts/consola.ttf"
#else
        "/usr/share/fonts/truetype/dejavu/DejaVuSansMono.ttf"
#endif
    };

    ImFont* BodyFont = nullptr;
    ImFont* HeadingFont = nullptr;
    ImFont* MonoFont = nullptr;
    const char* LoadedBodyPath = nullptr;
    for (const char* FontPath : FontCandidates)
    {
        if (std::filesystem::exists(FontPath))
        {
            BodyFont = IO.Fonts->AddFontFromFileTTF(
                FontPath, FontPx, &BodyCfg, reinterpret_cast<const ImWchar*>(FontGlyphRanges.data()));
            if (BodyFont)
            {
                LoadedBodyPath = FontPath;
                UNICORN_LOG(LogTemp, Display, "编辑器已加载中文字体: %s (%.0fpx, DPI=%.2fx)", FontPath, FontPx, DpiScale);
                break;
            }
        }
    }
    if (!BodyFont)
    {
        BodyFont = IO.Fonts->AddFontDefault();
        UNICORN_LOG(LogTemp, Warning, "未找到中文字体，回退至 ImGui 默认字体");
    }
    else
    {
        for (const char* HPath : HeadingCandidates)
        {
            if (std::filesystem::exists(HPath))
            {
                ImFontConfig HCfg = BodyCfg;
                HeadingFont = IO.Fonts->AddFontFromFileTTF(
                    HPath, HeadingPx, &HCfg, reinterpret_cast<const ImWchar*>(FontGlyphRanges.data()));
                if (HeadingFont) break;
            }
        }
        for (const char* MPath : MonoCandidates)
        {
            if (std::filesystem::exists(MPath))
            {
                ImFontConfig MCfg = BodyCfg;
                MonoFont = IO.Fonts->AddFontFromFileTTF(MPath, MonoPx, &MCfg, IO.Fonts->GetGlyphRangesDefault());
                if (MonoFont && LoadedBodyPath)
                {
                    ImFontConfig MergeCfg = BodyCfg;
                    MergeCfg.MergeMode = true;
                    IO.Fonts->AddFontFromFileTTF(
                        LoadedBodyPath, MonoPx, &MergeCfg, reinterpret_cast<const ImWchar*>(FontGlyphRanges.data()));
                }
                if (MonoFont) break;
            }
        }
    }
    IO.FontDefault = BodyFont;
    EditorUI::SetEditorUiFonts(BodyFont, HeadingFont, MonoFont);

    // Create dedicated descriptor pool for ImGui fonts, offscreen viewport & pass snapshot previews
    VkDescriptorPoolSize PoolSizes[] = {
        { VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER, 1024 }
    };
    VkDescriptorPoolCreateInfo PoolInfo{};
    PoolInfo.sType = VK_STRUCTURE_TYPE_DESCRIPTOR_POOL_CREATE_INFO;
    PoolInfo.flags = VK_DESCRIPTOR_POOL_CREATE_FREE_DESCRIPTOR_SET_BIT;
    PoolInfo.maxSets = 1024;
    PoolInfo.poolSizeCount = 1;
    PoolInfo.pPoolSizes = PoolSizes;
    if (vkCreateDescriptorPool(VulkanRHI.Device, &PoolInfo, nullptr, &ImGuiDescriptorPool) != VK_SUCCESS)
    {
        UNICORN_LOG(LogTemp, Error, "创建 ImGui VkDescriptorPool 失败");
        return false;
    }

    // Sampler for displaying offscreen ViewportRT in SViewportPanel
    VkSamplerCreateInfo SampInfo{};
    SampInfo.sType = VK_STRUCTURE_TYPE_SAMPLER_CREATE_INFO;
    SampInfo.magFilter = VK_FILTER_LINEAR;
    SampInfo.minFilter = VK_FILTER_LINEAR;
    SampInfo.addressModeU = VK_SAMPLER_ADDRESS_MODE_CLAMP_TO_EDGE;
    SampInfo.addressModeV = VK_SAMPLER_ADDRESS_MODE_CLAMP_TO_EDGE;
    SampInfo.addressModeW = VK_SAMPLER_ADDRESS_MODE_CLAMP_TO_EDGE;
    vkCreateSampler(VulkanRHI.Device, &SampInfo, nullptr, &ViewportImGuiSampler);

    if (!ImGui_ImplSDL2_InitForVulkan(Window))
    {
        UNICORN_LOG(LogTemp, Error, "ImGui_ImplSDL2_InitForVulkan 失败");
        return false;
    }

    const VkFormat SwapFmt = FVulkanDynamicRHI::ToVkFormat(
        VulkanRHI.GetViewport()->GetCurrentBackBuffer()->GetDesc().Format);
    ImGui_ImplVulkan_LoadFunctions([](const char* FunctionName, void* UserData) {
        return vkGetInstanceProcAddr(static_cast<VkInstance>(UserData), FunctionName);
    }, VulkanRHI.Instance);

    ImGui_ImplVulkan_InitInfo InitInfo{};
    InitInfo.Instance = VulkanRHI.Instance;
    InitInfo.PhysicalDevice = VulkanRHI.PhysicalDevice;
    InitInfo.Device = VulkanRHI.Device;
    InitInfo.QueueFamily = VulkanRHI.GraphicsQueueFamily;
    InitInfo.Queue = VulkanRHI.GraphicsQueue;
    InitInfo.DescriptorPool = ImGuiDescriptorPool;
    InitInfo.MinImageCount = 2;
    InitInfo.ImageCount = 3;
    InitInfo.MSAASamples = VK_SAMPLE_COUNT_1_BIT;
    InitInfo.UseDynamicRendering = true;
    InitInfo.PipelineRenderingCreateInfo.sType = VK_STRUCTURE_TYPE_PIPELINE_RENDERING_CREATE_INFO;
    InitInfo.PipelineRenderingCreateInfo.colorAttachmentCount = 1;
    InitInfo.PipelineRenderingCreateInfo.pColorAttachmentFormats = &SwapFmt;
    InitInfo.CheckVkResultFn = CheckVkResult;

    if (!ImGui_ImplVulkan_Init(&InitInfo))
    {
        UNICORN_LOG(LogTemp, Error, "ImGui_ImplVulkan_Init 失败");
        ImGui_ImplSDL2_Shutdown();
        return false;
    }

    bImGuiInitialized = true;
    EditorUI::UpdateNativeWindowChrome(Window);
    return true;
}

void UEditorEngine::ShutdownImGui()
{
    if (!bImGuiInitialized) return;
    VulkanRHI.WaitIdle();
    ImGui_ImplVulkan_Shutdown();
    ImGui_ImplSDL2_Shutdown();
    if (ViewportImGuiSampler)
    {
        vkDestroySampler(VulkanRHI.Device, ViewportImGuiSampler, nullptr);
        ViewportImGuiSampler = nullptr;
    }
    if (ImGuiDescriptorPool)
    {
        vkDestroyDescriptorPool(VulkanRHI.Device, ImGuiDescriptorPool, nullptr);
        ImGuiDescriptorPool = nullptr;
    }
    ImGui::DestroyContext();
    bImGuiInitialized = false;
}

void UEditorEngine::ApplyEditorTheme(float DpiScale)
{
    EditorUI::InitializeEditorUiStyle(DpiScale);
}

struct UEditorEngine::FEditorPassSnapshotHook final : public IRDGPassSnapshotHook
{
    FVulkanDynamicRHI& RHI;
    const FPinInspectPass& InspectPass;

    struct FPreviewEntry
    {
        FRHITextureRef Texture;
        FRHITextureRef RawTexture;
        FIntPoint Size{ 0, 0 };
        uint32 OrigWidth = 0;
        uint32 OrigHeight = 0;
        EPixelFormat OrigFormat = EPixelFormat::Unknown;
        uint64 CaptureGen = 0;
        ERHIAccess CurrentAccess = ERHIAccess::Unknown;
        ERHIAccess RawAccess = ERHIAccess::Unknown;
        VkDescriptorSet ImGuiDescSet = nullptr;
    };

    struct FPixelReadbackSlot
    {
        FRHIBufferRef StagingBuffer;
        FString Key;
        uint32 Width = 0;
        uint32 Height = 0;
        uint32 OrigWidth = 0;
        uint32 OrigHeight = 0;
        EPixelFormat OrigFormat = EPixelFormat::Unknown;
        uint64 Gen = 0;
        float NearZ = 10.0f;
        bool bInFlight = false;
    };

    FRHITextureRef InspectDisplayTex;
    FIntPoint InspectDisplaySize{ 0, 0 };
    ERHIAccess InspectDisplayAccess = ERHIAccess::Unknown;
    VkDescriptorSet InspectImGuiDescSet = nullptr;
    FTextureInspectRequest PendingInspectReq{};
    FString PendingPixelReadbackKey;
    FString LastInspectKey;
    uint32 LastInspectMode = 0;
    uint32 LastInspectMask = 0xFu;
    uint64 LastInspectGen = 0;
    FString LastSubmittedPixelKey;
    uint64 LastSubmittedPixelGen = 0;
    FPixelReadbackSlot PixelReadbackSlots[GMaxFramesInFlight]{};
    FTexturePixelSnapshot PixelCache{};
    FString LastPixelKey;
    uint64 LastPixelGen = 0;

    struct FBufferStagingEntry
    {
        FRHIBufferRef StagingBuffer;
        uint64 TotalBufferBytes = 0;
        uint64 ByteOffset = 0;
        uint64 CopiedBytes = 0;
        bool bValid = false;
    };

    mutable std::mutex MapMutex;
    TMap<FString, FPreviewEntry> Entries;
    TMap<FString, FBufferStagingEntry> BufferEntries;
    bool bCaptureAllPasses = false;
    TArray<FString> ExpandedPassKeys;
    TArray<FBufferInspectRequest> RequestedBuffers;
    float NearZ = 10.0f;
    float Exposure = 1.25f;

    FEditorPassSnapshotHook(FVulkanDynamicRHI& InRHI, const FPinInspectPass& InInspectPass)
        : RHI(InRHI), InspectPass(InInspectPass)
    {
    }

    ~FEditorPassSnapshotHook() override
    {
        ClearAll();
    }

    void ConfigureForFrame(
        bool bInCaptureAll,
        const TArray<FString>& InExpandedKeys,
        const TArray<FBufferInspectRequest>& InRequestedBuffers,
        float InNearZ,
        float InExposure)
    {
        std::lock_guard<std::mutex> Lock(MapMutex);
        bCaptureAllPasses = bInCaptureAll;
        ExpandedPassKeys = InExpandedKeys;
        RequestedBuffers = InRequestedBuffers;
        NearZ = InNearZ;
        Exposure = InExposure;
    }

    bool ShouldCaptureBuffer(const FString& SnapshotKey) const override
    {
        std::lock_guard<std::mutex> Lock(MapMutex);
        if (bCaptureAllPasses)
        {
            return true;
        }
        for (const auto& Req : RequestedBuffers)
        {
            if (Req.SnapshotKey == SnapshotKey) return true;
        }
        return false;
    }

    void CaptureBuffer(
        FRHICommandList& RHICmdList,
        const FString& SnapshotKey,
        const FRHIBufferRef& Buffer,
        const FRHIBufferDesc& Desc,
        ERHIAccess& InOutCurrentAccess,
        bool /*bIsOutput*/) override
    {
        if (!Buffer || Desc.SizeBytes == 0) return;

        uint64 ByteOffset = 0;
        {
            std::lock_guard<std::mutex> Lock(MapMutex);
            for (const auto& Req : RequestedBuffers)
            {
                if (Req.SnapshotKey == SnapshotKey)
                {
                    ByteOffset = Req.ByteOffset;
                    break;
                }
            }
        }
        ByteOffset = (ByteOffset / 4ull) * 4ull;
        if (ByteOffset >= Desc.SizeBytes) ByteOffset = 0;

        constexpr uint64 MaxCaptureBytes = 256ull * 1024ull;
        uint64 CopyBytes = std::min(Desc.SizeBytes - ByteOffset, MaxCaptureBytes);
        CopyBytes = (CopyBytes / 4ull) * 4ull;
        if (CopyBytes == 0) return;

        FRHIBufferRef Staging;
        {
            std::lock_guard<std::mutex> Lock(MapMutex);
            auto& Entry = BufferEntries[SnapshotKey];
            if (!Entry.StagingBuffer || Entry.StagingBuffer->GetSize() < CopyBytes)
            {
                FRHIBufferDesc SD{};
                SD.SizeBytes = std::max<uint64>(CopyBytes, 4096ull);
                SD.Usage = EBufferUsageFlags::TransferDst | EBufferUsageFlags::CpuVisible;
                SD.DebugName = "DevBufStage_" + SnapshotKey;
                Entry.StagingBuffer = RHI.CreateBuffer(SD, nullptr);
            }
            Staging = Entry.StagingBuffer;
            Entry.TotalBufferBytes = Desc.SizeBytes;
            Entry.ByteOffset = ByteOffset;
            Entry.CopiedBytes = CopyBytes;
            Entry.bValid = (Staging != nullptr);
        }
        if (!Staging) return;

        if (InOutCurrentAccess != ERHIAccess::CopySrc)
        {
            RHICmdList.TransitionBuffer(Buffer, InOutCurrentAccess, ERHIAccess::CopySrc);
            InOutCurrentAccess = ERHIAccess::CopySrc;
        }
        RHICmdList.CopyBuffer(Buffer, ByteOffset, Staging, 0, CopyBytes);
    }

    bool ReadBufferSnapshot(const FString& SnapshotKey, FBufferSnapshotData& OutData) const
    {
        std::lock_guard<std::mutex> Lock(MapMutex);
        auto It = BufferEntries.find(SnapshotKey);
        if (It == BufferEntries.end() || !It->second.bValid || !It->second.StagingBuffer)
        {
            return false;
        }
        const void* Mapped = It->second.StagingBuffer->GetMappedData();
        if (!Mapped || It->second.CopiedBytes == 0) return false;
        OutData.TotalBufferBytes = It->second.TotalBufferBytes;
        OutData.ByteOffset = It->second.ByteOffset;
        OutData.Bytes.resize(static_cast<size_t>(It->second.CopiedBytes));
        std::memcpy(OutData.Bytes.data(), Mapped, static_cast<size_t>(It->second.CopiedBytes));
        return true;
    }

    TMap<FString, FBufferSnapshotData> CopyAllBufferSnapshots() const
    {
        TMap<FString, FBufferSnapshotData> Out;
        std::lock_guard<std::mutex> Lock(MapMutex);
        for (const auto& KV : BufferEntries)
        {
            if (!KV.second.bValid || !KV.second.StagingBuffer) continue;
            const void* Mapped = KV.second.StagingBuffer->GetMappedData();
            if (!Mapped || KV.second.CopiedBytes == 0) continue;
            FBufferSnapshotData D;
            D.TotalBufferBytes = KV.second.TotalBufferBytes;
            D.ByteOffset = KV.second.ByteOffset;
            D.Bytes.resize(static_cast<size_t>(KV.second.CopiedBytes));
            std::memcpy(D.Bytes.data(), Mapped, static_cast<size_t>(KV.second.CopiedBytes));
            Out[KV.first] = std::move(D);
        }
        return Out;
    }

    bool ShouldCapturePass(uint32 /*ExecOrderIdx*/, const FString& StageId, const FString& PassName) const override
    {
        std::lock_guard<std::mutex> Lock(MapMutex);
        if (bCaptureAllPasses)
        {
            return true;
        }
        const FString Key = StageId + "|" + PassName;
        return std::find(ExpandedPassKeys.begin(), ExpandedPassKeys.end(), Key) != ExpandedPassKeys.end();
    }

    static EPinInspectMode ChooseInspectMode(const FString& SnapshotKey, const FRHITextureDesc& Desc)
    {
        if (Desc.Format == EPixelFormat::R32_UINT)
            return EPinInspectMode::UintHash;
        if (Desc.Format == EPixelFormat::D32_SFLOAT || Desc.Format == EPixelFormat::D24_UNORM_S8_UINT)
        {
            if (SnapshotKey.find("Shadow") != FString::npos) return EPinInspectMode::ShadowAtlas;
            return EPinInspectMode::SceneDepth;
        }
        if (SnapshotKey.find("HiZ") != FString::npos)
            return EPinInspectMode::HiZPyramid;
        if (SnapshotKey.find("MotionVector") != FString::npos || Desc.Format == EPixelFormat::R16G16_SFLOAT)
            return EPinInspectMode::MotionVector;
        if (SnapshotKey.find("Normal") != FString::npos)
            return EPinInspectMode::WorldNormal;
        if (Desc.Format == EPixelFormat::R16G16B16A16_SFLOAT || Desc.Format == EPixelFormat::R32G32B32A32_SFLOAT)
            return EPinInspectMode::HDRACES;
        if (Desc.Format == EPixelFormat::R32_SFLOAT || Desc.Format == EPixelFormat::R8_UNORM)
            return EPinInspectMode::GrayscaleR;
        return EPinInspectMode::RawPassthrough;
    }

    void CaptureTexture(
        FRHICommandList& RHICmdList,
        const FString& SnapshotKey,
        const FRHITextureRef& Texture,
        const FRHITextureDesc& Desc,
        ERHIAccess& InOutCurrentAccess,
        bool /*bIsOutput*/,
        bool bMip0Only = false) override
    {
        if (!Texture || Desc.Width == 0 || Desc.Height == 0 || Desc.Depth > 1)
        {
            return;
        }

        const uint32 MaxDim = bCaptureAllPasses ? 320u : 512u;
        const float Scale = std::min(1.0f, static_cast<float>(MaxDim) / static_cast<float>(std::max(Desc.Width, Desc.Height)));
        const uint32 PrevW = std::max(16u, static_cast<uint32>(std::round(static_cast<float>(Desc.Width) * Scale)));
        const uint32 PrevH = std::max(16u, static_cast<uint32>(std::round(static_cast<float>(Desc.Height) * Scale)));
        const FIntPoint PrevSize{ static_cast<int32>(PrevW), static_cast<int32>(PrevH) };

        FRHITextureRef DstTex;
        FRHITextureRef RawTex;
        ERHIAccess PrevDstAccess = ERHIAccess::Unknown;
        ERHIAccess PrevRawAccess = ERHIAccess::Unknown;
        {
            std::lock_guard<std::mutex> Lock(MapMutex);
            auto& Entry = Entries[SnapshotKey];
            if (!Entry.Texture || Entry.Size.X != PrevSize.X || Entry.Size.Y != PrevSize.Y)
            {
                if (Entry.ImGuiDescSet)
                {
                    VkDescriptorSet OldSet = Entry.ImGuiDescSet;
                    RHI.EnqueueNativeDeferredDeletion([OldSet]() { ImGui_ImplVulkan_RemoveTexture(OldSet); });
                    Entry.ImGuiDescSet = nullptr;
                }
                FRHITextureDesc PD{};
                PD.Width = PrevW;
                PD.Height = PrevH;
                PD.Depth = 1;
                PD.MipLevels = 1;
                PD.Format = EPixelFormat::R8G8B8A8_UNORM;
                PD.Usage = ETextureUsageFlags::RenderTarget | ETextureUsageFlags::Sampled;
                PD.DebugName = "DevPreview_" + SnapshotKey;
                Entry.Texture = RHI.CreateTexture2D(PD);

                FRHITextureDesc RD = PD;
                RD.Format = EPixelFormat::R32G32B32A32_SFLOAT;
                RD.Usage = ETextureUsageFlags::RenderTarget | ETextureUsageFlags::Sampled | ETextureUsageFlags::TransferSrc;
                RD.DebugName = "DevRaw_" + SnapshotKey;
                Entry.RawTexture = RHI.CreateTexture2D(RD);

                Entry.Size = PrevSize;
                Entry.CurrentAccess = ERHIAccess::Unknown;
                Entry.RawAccess = ERHIAccess::Unknown;
            }
            Entry.OrigWidth = Desc.Width;
            Entry.OrigHeight = Desc.Height;
            Entry.OrigFormat = Desc.Format;
            DstTex = Entry.Texture;
            RawTex = Entry.RawTexture;
            PrevDstAccess = Entry.CurrentAccess;
            PrevRawAccess = Entry.RawAccess;
        }

        if (!DstTex)
        {
            return;
        }

        FRHIBarrierBatch PreBatch;
        if (InOutCurrentAccess != ERHIAccess::SRVGraphics)
        {
            FRHITextureBarrier SrcB{};
            SrcB.Texture = Texture;
            SrcB.Before = InOutCurrentAccess;
            SrcB.After = ERHIAccess::SRVGraphics;
            SrcB.BaseMipLevel = 0;
            SrcB.MipLevelCount = bMip0Only ? 1u : UINT32_MAX;
            SrcB.BaseArrayLayer = 0;
            SrcB.ArrayLayerCount = bMip0Only ? 1u : UINT32_MAX;
            PreBatch.TextureBarriers.push_back(SrcB);
        }
        PreBatch.TextureBarriers.push_back({ DstTex, PrevDstAccess, ERHIAccess::RTV });
        if (RawTex)
        {
            PreBatch.TextureBarriers.push_back({ RawTex, PrevRawAccess, ERHIAccess::RTV });
        }
        RHICmdList.SubmitBarrierBatch(PreBatch);
        InOutCurrentAccess = ERHIAccess::SRVGraphics;

        const EPinInspectMode Mode = ChooseInspectMode(SnapshotKey, Desc);
        InspectPass.RecordPreviewDraw(RHICmdList, Texture, DstTex, PrevSize, Mode, NearZ, Exposure);
        if (RawTex)
        {
            InspectPass.RecordRawDumpDraw(RHICmdList, Texture, RawTex, PrevSize, Desc.Format == EPixelFormat::R32_UINT);
        }

        FRHIBarrierBatch PostBatch;
        PostBatch.TextureBarriers.push_back({ DstTex, ERHIAccess::RTV, ERHIAccess::SRVGraphics });
        if (RawTex)
        {
            PostBatch.TextureBarriers.push_back({ RawTex, ERHIAccess::RTV, ERHIAccess::SRVGraphics });
        }
        RHICmdList.SubmitBarrierBatch(PostBatch);

        std::lock_guard<std::mutex> Lock(MapMutex);
        auto It = Entries.find(SnapshotKey);
        if (It != Entries.end() && It->second.Texture == DstTex)
        {
            It->second.CurrentAccess = ERHIAccess::SRVGraphics;
            if (It->second.RawTexture == RawTex && RawTex)
            {
                It->second.RawAccess = ERHIAccess::SRVGraphics;
            }
            ++It->second.CaptureGen;
        }
    }

    void* GetOrCreateImGuiTexId(const FString& SnapshotKey, VkSampler Sampler)
    {
        if (!Sampler) return nullptr;
        std::lock_guard<std::mutex> Lock(MapMutex);
        auto It = Entries.find(SnapshotKey);
        if (It == Entries.end() || !It->second.Texture || It->second.CurrentAccess != ERHIAccess::SRVGraphics)
        {
            return nullptr;
        }
        if (!It->second.ImGuiDescSet)
        {
            auto VkTex = std::static_pointer_cast<FVulkanTexture>(It->second.Texture);
            if (VkTex && VkTex->ImageView != VK_NULL_HANDLE)
            {
                It->second.ImGuiDescSet = ImGui_ImplVulkan_AddTexture(
                    Sampler, VkTex->ImageView, VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL);
            }
        }
        return It->second.ImGuiDescSet;
    }

    bool HasPendingInspectOrReadback() const
    {
        std::lock_guard<std::mutex> Lock(MapMutex);
        for (uint32 s = 0; s < GMaxFramesInFlight; ++s)
        {
            if (PixelReadbackSlots[s].bInFlight)
            {
                return true;
            }
        }
        if (PendingInspectReq.bActive)
        {
            auto It = Entries.find(PendingInspectReq.SnapshotKey);
            if (It != Entries.end() && It->second.RawTexture && It->second.RawAccess == ERHIAccess::SRVGraphics)
            {
                const bool bNeedRedraw = !InspectDisplayTex ||
                    InspectDisplaySize.X != It->second.Size.X || InspectDisplaySize.Y != It->second.Size.Y ||
                    LastInspectKey != PendingInspectReq.SnapshotKey || LastInspectMode != PendingInspectReq.InspectMode ||
                    LastInspectMask != PendingInspectReq.ChannelMask || LastInspectGen != It->second.CaptureGen;
                if (bNeedRedraw)
                {
                    return true;
                }
            }
        }
        if (!PendingPixelReadbackKey.empty())
        {
            auto It = Entries.find(PendingPixelReadbackKey);
            if (It != Entries.end() && It->second.RawTexture && It->second.RawAccess == ERHIAccess::SRVGraphics)
            {
                if (LastSubmittedPixelKey != PendingPixelReadbackKey || LastSubmittedPixelGen != It->second.CaptureGen)
                {
                    return true;
                }
            }
        }
        return false;
    }

    // Executed strictly on RenderThread inside RenderEditorFrame (zero GameThread RHI submit, zero ImmediateSubmit).
    void RecordInspectAndReadbackOnRenderThread(FRHICommandList& Cmd, uint64 FrameIndex)
    {
        // 1. Inspect Display Redraw (for fullscreen zoom viewer mode/channel switching)
        FTextureInspectRequest ReqCopy{};
        FRHITextureRef InspectRawTex;
        FIntPoint RawSize{ 0, 0 };
        uint64 InspectGen = 0;
        float NearZCopy = 10.0f;
        float ExpCopy = 1.25f;
        bool bNeedRedraw = false;
        {
            std::lock_guard<std::mutex> Lock(MapMutex);
            ReqCopy = PendingInspectReq;
            if (ReqCopy.bActive)
            {
                auto It = Entries.find(ReqCopy.SnapshotKey);
                if (It != Entries.end() && It->second.RawTexture && It->second.RawAccess == ERHIAccess::SRVGraphics)
                {
                    RawSize = It->second.Size;
                    InspectGen = It->second.CaptureGen;
                    NearZCopy = NearZ;
                    ExpCopy = Exposure;
                    bNeedRedraw = !InspectDisplayTex ||
                        InspectDisplaySize.X != RawSize.X || InspectDisplaySize.Y != RawSize.Y ||
                        LastInspectKey != ReqCopy.SnapshotKey || LastInspectMode != ReqCopy.InspectMode ||
                        LastInspectMask != ReqCopy.ChannelMask || LastInspectGen != InspectGen;
                    if (bNeedRedraw)
                    {
                        InspectRawTex = It->second.RawTexture;
                    }
                }
            }
        }

        if (bNeedRedraw && InspectRawTex && RawSize.X > 0 && RawSize.Y > 0)
        {
            FRHITextureRef TargetTex;
            ERHIAccess PrevAccess = ERHIAccess::Unknown;
            {
                std::lock_guard<std::mutex> Lock(MapMutex);
                if (!InspectDisplayTex || InspectDisplaySize.X != RawSize.X || InspectDisplaySize.Y != RawSize.Y)
                {
                    if (InspectImGuiDescSet)
                    {
                        VkDescriptorSet OldSet = InspectImGuiDescSet;
                        RHI.EnqueueNativeDeferredDeletion([OldSet]() { ImGui_ImplVulkan_RemoveTexture(OldSet); });
                        InspectImGuiDescSet = nullptr;
                    }
                    FRHITextureDesc PD{};
                    PD.Width = static_cast<uint32>(RawSize.X);
                    PD.Height = static_cast<uint32>(RawSize.Y);
                    PD.Depth = 1;
                    PD.MipLevels = 1;
                    PD.Format = EPixelFormat::R8G8B8A8_UNORM;
                    PD.Usage = ETextureUsageFlags::RenderTarget | ETextureUsageFlags::Sampled;
                    PD.DebugName = "DevInspectDisplay";
                    InspectDisplayTex = RHI.CreateTexture2D(PD);
                    InspectDisplaySize = RawSize;
                    InspectDisplayAccess = ERHIAccess::Unknown;
                }
                TargetTex = InspectDisplayTex;
                PrevAccess = InspectDisplayAccess;
            }
            if (TargetTex)
            {
                FRHIBarrierBatch Pre;
                Pre.TextureBarriers.push_back({ TargetTex, PrevAccess, ERHIAccess::RTV });
                Cmd.SubmitBarrierBatch(Pre);

                // RawTexture already stores unpacked floats (and unpacked VisID in RG), so use float preview PSO
                EPinInspectMode DrawMode = static_cast<EPinInspectMode>(ReqCopy.InspectMode);
                if (DrawMode == EPinInspectMode::UintHash || DrawMode == EPinInspectMode::UintClusterID ||
                    DrawMode == EPinInspectMode::UintPrimID || DrawMode == EPinInspectMode::UintMaterialDepth)
                {
                    DrawMode = EPinInspectMode::RawPassthrough;
                }
                InspectPass.RecordPreviewDraw(Cmd, InspectRawTex, TargetTex, RawSize, DrawMode, NearZCopy, ExpCopy, ReqCopy.ChannelMask);

                FRHIBarrierBatch Post;
                Post.TextureBarriers.push_back({ TargetTex, ERHIAccess::RTV, ERHIAccess::SRVGraphics });
                Cmd.SubmitBarrierBatch(Post);

                std::lock_guard<std::mutex> Lock(MapMutex);
                InspectDisplayAccess = ERHIAccess::SRVGraphics;
                LastInspectKey = ReqCopy.SnapshotKey;
                LastInspectMode = ReqCopy.InspectMode;
                LastInspectMask = ReqCopy.ChannelMask;
                LastInspectGen = InspectGen;
            }
        }

        // 2. Ring-buffered async staging pixel readback for hover inspector
        const uint32 Slot = static_cast<uint32>(FrameIndex % GMaxFramesInFlight);

        // Harvest this slot FIRST inside ExecuteCustomNative: FrameSyncs[Slot] timeline wait has already completed!
        bool bHasInFlightSlot = false;
        FRHIBufferRef HarvestBuf;
        FString HarvestKey;
        uint32 HW = 0, HH = 0, HOrigW = 0, HOrigH = 0;
        EPixelFormat HOrigFmt = EPixelFormat::Unknown;
        uint64 HGen = 0;
        float HNearZ = 10.0f;
        {
            std::lock_guard<std::mutex> Lock(MapMutex);
            auto& RS = PixelReadbackSlots[Slot];
            if (RS.bInFlight && RS.StagingBuffer)
            {
                bHasInFlightSlot = true;
                HarvestBuf = RS.StagingBuffer;
                HarvestKey = RS.Key;
                HW = RS.Width;
                HH = RS.Height;
                HOrigW = RS.OrigWidth;
                HOrigH = RS.OrigHeight;
                HOrigFmt = RS.OrigFormat;
                HGen = RS.Gen;
                HNearZ = RS.NearZ;
                RS.bInFlight = false;
            }
        }
        if (bHasInFlightSlot && HarvestBuf)
        {
            Cmd.ExecuteCustomNative([this, HarvestBuf, HarvestKey, HW, HH, HOrigW, HOrigH, HOrigFmt, HGen, HNearZ](void*)
            {
                const size_t FloatCount = static_cast<size_t>(HW) * static_cast<size_t>(HH) * 4ull;
                const uint64 BytesNeeded = static_cast<uint64>(FloatCount) * sizeof(float);
                if (FloatCount == 0 || !HarvestBuf->GetMappedData() || HarvestBuf->GetSize() < BytesNeeded)
                {
                    return;
                }
                TArray<float> Buf(FloatCount);
                std::memcpy(Buf.data(), HarvestBuf->GetMappedData(), static_cast<size_t>(BytesNeeded));
                std::lock_guard<std::mutex> Lock(MapMutex);
                if (HGen >= LastPixelGen || LastPixelKey != HarvestKey)
                {
                    PixelCache.Width = HW;
                    PixelCache.Height = HH;
                    PixelCache.OrigWidth = HOrigW;
                    PixelCache.OrigHeight = HOrigH;
                    PixelCache.OrigFormat = HOrigFmt;
                    PixelCache.NearZ = HNearZ;
                    PixelCache.Gen = HGen;
                    PixelCache.RGBA32F = std::move(Buf);
                    LastPixelKey = HarvestKey;
                    LastPixelGen = HGen;
                }
            });
        }

        // Enqueue new async copy into this slot if requested key/gen changed
        FString ReadKey;
        FRHITextureRef ReadRawTex;
        uint32 RW = 0, RH = 0, ROrigW = 0, ROrigH = 0;
        EPixelFormat ROrigFmt = EPixelFormat::Unknown;
        uint64 RGen = 0;
        float RNearZ = 10.0f;
        FRHIBufferRef CopyStaging;
        {
            std::lock_guard<std::mutex> Lock(MapMutex);
            if (!PendingPixelReadbackKey.empty())
            {
                auto It = Entries.find(PendingPixelReadbackKey);
                if (It != Entries.end() && It->second.RawTexture && It->second.RawAccess == ERHIAccess::SRVGraphics)
                {
                    if (LastSubmittedPixelKey != PendingPixelReadbackKey || LastSubmittedPixelGen != It->second.CaptureGen)
                    {
                        ReadKey = PendingPixelReadbackKey;
                        ReadRawTex = It->second.RawTexture;
                        RW = static_cast<uint32>(It->second.Size.X);
                        RH = static_cast<uint32>(It->second.Size.Y);
                        ROrigW = It->second.OrigWidth;
                        ROrigH = It->second.OrigHeight;
                        ROrigFmt = It->second.OrigFormat;
                        RGen = It->second.CaptureGen;
                        RNearZ = NearZ;

                        const uint64 BytesNeeded = static_cast<uint64>(RW) * static_cast<uint64>(RH) * 4ull * sizeof(float);
                        auto& RS = PixelReadbackSlots[Slot];
                        if (!RS.StagingBuffer || RS.StagingBuffer->GetSize() < BytesNeeded)
                        {
                            FRHIBufferDesc SD{};
                            SD.SizeBytes = std::max<uint64>(BytesNeeded, 64ull * 1024ull);
                            SD.Usage = EBufferUsageFlags::TransferDst | EBufferUsageFlags::CpuVisible;
                            SD.DebugName = FString("DevTexReadback_") + std::to_string(Slot);
                            RS.StagingBuffer = RHI.CreateBuffer(SD, nullptr);
                        }
                        CopyStaging = RS.StagingBuffer;
                        if (CopyStaging)
                        {
                            RS.Key = ReadKey;
                            RS.Width = RW;
                            RS.Height = RH;
                            RS.OrigWidth = ROrigW;
                            RS.OrigHeight = ROrigH;
                            RS.OrigFormat = ROrigFmt;
                            RS.Gen = RGen;
                            RS.NearZ = RNearZ;
                            RS.bInFlight = true;
                            LastSubmittedPixelKey = ReadKey;
                            LastSubmittedPixelGen = RGen;
                        }
                    }
                }
            }
        }

        if (ReadRawTex && CopyStaging && RW > 0 && RH > 0)
        {
            FRHIBarrierBatch PreCopy;
            PreCopy.TextureBarriers.push_back({ ReadRawTex, ERHIAccess::SRVGraphics, ERHIAccess::CopySrc });
            Cmd.SubmitBarrierBatch(PreCopy);

            auto VkTex = std::static_pointer_cast<FVulkanTexture>(ReadRawTex);
            auto VkBuf = std::static_pointer_cast<FVulkanBuffer>(CopyStaging);
            Cmd.ExecuteCustomNative([VkTex, VkBuf, RW, RH](void* NativeCmd)
            {
                if (!VkTex || VkTex->Image == VK_NULL_HANDLE || !VkBuf || VkBuf->Buffer == VK_NULL_HANDLE)
                {
                    return;
                }
                VkBufferImageCopy Region{};
                Region.bufferOffset = 0;
                Region.bufferRowLength = 0;
                Region.bufferImageHeight = 0;
                Region.imageSubresource.aspectMask = VK_IMAGE_ASPECT_COLOR_BIT;
                Region.imageSubresource.mipLevel = 0;
                Region.imageSubresource.baseArrayLayer = 0;
                Region.imageSubresource.layerCount = 1;
                Region.imageOffset = { 0, 0, 0 };
                Region.imageExtent = { RW, RH, 1 };
                vkCmdCopyImageToBuffer(
                    static_cast<VkCommandBuffer>(NativeCmd),
                    VkTex->Image,
                    VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL,
                    VkBuf->Buffer,
                    1,
                    &Region);
            });

            FRHIBarrierBatch PostCopy;
            PostCopy.TextureBarriers.push_back({ ReadRawTex, ERHIAccess::CopySrc, ERHIAccess::SRVGraphics });
            Cmd.SubmitBarrierBatch(PostCopy);
        }
    }

    void* GetOrCreateInspectImGuiTexId(const FTextureInspectRequest& Req, VkSampler Sampler)
    {
        if (!Req.bActive || !Sampler) return nullptr;
        std::lock_guard<std::mutex> Lock(MapMutex);
        PendingInspectReq = Req;

        if (!InspectDisplayTex || InspectDisplayAccess != ERHIAccess::SRVGraphics || LastInspectKey != Req.SnapshotKey)
        {
            return nullptr;
        }
        if (!InspectImGuiDescSet)
        {
            auto VkTex = std::static_pointer_cast<FVulkanTexture>(InspectDisplayTex);
            if (VkTex && VkTex->ImageView != VK_NULL_HANDLE)
            {
                InspectImGuiDescSet = ImGui_ImplVulkan_AddTexture(
                    Sampler, VkTex->ImageView, VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL);
            }
        }
        return InspectImGuiDescSet;
    }

    bool ReadTexturePixels(const FString& SnapshotKey, FTexturePixelSnapshot& OutPixels)
    {
        std::lock_guard<std::mutex> Lock(MapMutex);
        PendingPixelReadbackKey = SnapshotKey;
        if (LastPixelKey != SnapshotKey || PixelCache.Width == 0 || PixelCache.Height == 0 || PixelCache.RGBA32F.empty())
        {
            return false;
        }
        OutPixels = PixelCache;
        return true;
    }

    void ClearAll()
    {
        std::lock_guard<std::mutex> Lock(MapMutex);
        if (InspectImGuiDescSet)
        {
            VkDescriptorSet OldSet = InspectImGuiDescSet;
            RHI.EnqueueNativeDeferredDeletion([OldSet]() { ImGui_ImplVulkan_RemoveTexture(OldSet); });
            InspectImGuiDescSet = nullptr;
        }
        InspectDisplayTex.reset();
        InspectDisplaySize = { 0, 0 };
        InspectDisplayAccess = ERHIAccess::Unknown;
        PendingInspectReq = {};
        PendingPixelReadbackKey.clear();
        LastInspectKey.clear();
        LastInspectGen = 0;
        LastSubmittedPixelKey.clear();
        LastSubmittedPixelGen = 0;
        LastPixelKey.clear();
        LastPixelGen = 0;
        PixelCache = {};
        for (uint32 s = 0; s < GMaxFramesInFlight; ++s)
        {
            PixelReadbackSlots[s] = {};
        }
        for (auto& KV : Entries)
        {
            if (KV.second.ImGuiDescSet)
            {
                VkDescriptorSet OldSet = KV.second.ImGuiDescSet;
                RHI.EnqueueNativeDeferredDeletion([OldSet]() { ImGui_ImplVulkan_RemoveTexture(OldSet); });
                KV.second.ImGuiDescSet = nullptr;
            }
        }
        Entries.clear();
        BufferEntries.clear();
    }
};

void UEditorEngine::ClearPassSnapshots()
{
    if (PassSnapshotHook)
    {
        PassSnapshotHook->ClearAll();
    }
}

UEditorEngine::UEditorEngine() = default;
UEditorEngine::~UEditorEngine() = default;

void UEditorEngine::ReleaseViewportRT()
{
    if (ViewportImGuiDescSet)
    {
        ImGui_ImplVulkan_RemoveTexture(ViewportImGuiDescSet);
        ViewportImGuiDescSet = nullptr;
    }
    ViewportRT.reset();
    bViewportRTInitialized = false;
}

void UEditorEngine::RecreateViewportRT(uint32 NewW, uint32 NewH)
{
    NewW = std::max(64u, NewW);
    NewH = std::max(64u, NewH);
    if (ViewportRT && ViewportRTSize.X == static_cast<int32>(NewW) && ViewportRTSize.Y == static_cast<int32>(NewH))
    {
        return;
    }

    FRenderThread::Get().Flush();
    VulkanRHI.FlushRHIThread();
    VulkanRHI.WaitIdle();
    ReleaseViewportRT();
    ResetAllTransientPools();
    Pipeline.ResetHistoryResources();
    VulkanRHI.FlushDeferredDeletions(true);

    FRHITextureDesc D;
    D.Width = NewW;
    D.Height = NewH;
    D.Depth = 1;
    D.MipLevels = 1;
    D.Format = EPixelFormat::R8G8B8A8_SRGB;
    D.Usage = ETextureUsageFlags::RenderTarget | ETextureUsageFlags::Sampled | ETextureUsageFlags::TransferSrc;
    D.DebugName = "Editor_ViewportRT";
    ViewportRT = VulkanRHI.CreateTexture2D(D);
    ViewportRTSize = { static_cast<int32>(NewW), static_cast<int32>(NewH) };
    PendingViewportSize = ViewportRTSize;
    bViewportRTInitialized = false;

    if (ViewportRT && ViewportImGuiSampler)
    {
        auto VkTex = std::static_pointer_cast<FVulkanTexture>(ViewportRT);
        ViewportImGuiDescSet = ImGui_ImplVulkan_AddTexture(
            ViewportImGuiSampler, VkTex->ImageView, VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL);
    }
}

namespace
{
#ifdef _WIN32
    struct FPieCloseCtx
    {
        DWORD TargetPid = 0;
    };

    BOOL CALLBACK EnumClosePieWindowProc(HWND Hwnd, LPARAM LParam)
    {
        const auto* Ctx = reinterpret_cast<const FPieCloseCtx*>(LParam);
        DWORD Pid = 0;
        GetWindowThreadProcessId(Hwnd, &Pid);
        if (Pid == Ctx->TargetPid)
        {
            PostMessageW(Hwnd, WM_CLOSE, 0, 0);
        }
        return TRUE;
    }
#endif
}

void UEditorEngine::EnterPIE()
{
    if (bInPIE || !EditorWorld || ActiveImportTask) return;
#ifdef _WIN32
    PIESnapshotPath = FPaths::CacheDir() + "/PIE/PIE_Session.uscene";
    const FString CacheDir = !EditorWorld->SceneDirectory.empty()
        ? FPaths::SceneAssetCacheDir(EditorWorld->SceneDirectory)
        : FPaths::AssetCacheDir();

    if (!EditorWorld->SaveSceneToFile(PIESnapshotPath, /*bUpdateActivePaths=*/false, CacheDir))
    {
        ShowSceneToast("PIE 启动失败：无法写出临时场景快照");
        return;
    }

    wchar_t ExePathBuf[MAX_PATH]{};
    GetModuleFileNameW(nullptr, ExePathBuf, MAX_PATH);
    const std::filesystem::path GameExePath = std::filesystem::path(ExePathBuf).parent_path() / L"UnicornGame.exe";
    if (!std::filesystem::exists(GameExePath))
    {
        ShowSceneToast("PIE 启动失败：未找到同目录 UnicornGame.exe");
        UNICORN_LOG(LogTemp, Error, "PIE 启动失败，未找到: %s", WideToUtf8(GameExePath.wstring()).c_str());
        return;
    }

    FString CmdArgs = "\"" + WideToUtf8(GameExePath.wstring()) + "\" --scene \"" + PIESnapshotPath + "\" --pie --width 1280 --height 720";

    const auto& GA = Pipeline.GetGraphAsset();
    if (GA.GetPipelineMode() == ERenderPipelineMode::RayTracing)
    {
        CmdArgs += " --pipeline pathtrace";
    }
    const FString Vis = GA.GetStageImpl("Visibility");
    if (Vis == "ForwardVisibilityPass") CmdArgs += " --visibility forward";
    else if (Vis == "GPUDrivenVisibilityPass") CmdArgs += " --visibility gpudriven";

    const FString Light = GA.GetStageImpl("DeferredLighting");
    if (Light == "StandardDeferredLightingPass") CmdArgs += " --lighting standard";
    else if (Light == "ClusteredDeferredLightingPass") CmdArgs += " --lighting clustered";

    const FString GI = GA.GetStageImpl("GlobalIllumination");
    if (GI == "NullRenderPass") CmdArgs += " --gi off";
    else if (GI == "SSGIPass") CmdArgs += " --gi ssgi";
    else if (GI == "DDGIPass") CmdArgs += " --gi ddgi";
    else if (GI == "ReSTIRGIPass") CmdArgs += " --gi restir";
    else if (GI == "HybridGIPass") CmdArgs += " --gi hybrid";

    const FString Den = GA.GetStageImpl("GIDenoiser");
    if (Den == "NullRenderPass") CmdArgs += " --denoiser off";
    else if (Den == "ReLAXDenoiserPass") CmdArgs += " --denoiser relax";
    else if (Den == "BilateralDenoiserPass") CmdArgs += " --denoiser bilateral";
    else if (Den == "SVGFDenoiserPass") CmdArgs += " --denoiser svgf";

    const FString TAA = GA.GetStageImpl("TemporalAA");
    if (TAA == "NullRenderPass") CmdArgs += " --taa off";
    else if (TAA == "DLSSPass") CmdArgs += " --taa dlss";
    else if (TAA == "DLRRDenoiserPass") CmdArgs += " --taa dlrr";
    else if (TAA == "TSRPass") CmdArgs += " --taa tsr";
    else if (TAA == "TAAPass") CmdArgs += " --taa on";

    std::wstring CmdWide = Utf8ToWide(CmdArgs);
    const std::wstring WorkDirWide = std::filesystem::current_path().wstring();

    STARTUPINFOW SI{};
    SI.cb = sizeof(SI);
    PROCESS_INFORMATION PI{};
    if (!CreateProcessW(
            GameExePath.c_str(),
            CmdWide.data(),
            nullptr,
            nullptr,
            FALSE,
            0,
            nullptr,
            WorkDirWide.c_str(),
            &SI,
            &PI))
    {
        const DWORD Err = GetLastError();
        ShowSceneToast("PIE 启动失败：CreateProcessW 错误 " + std::to_string(Err));
        UNICORN_LOG(LogTemp, Error, "PIE CreateProcessW 失败 (Err=%lu): %s", Err, CmdArgs.c_str());
        return;
    }

    CloseHandle(PI.hThread);
    PIEProcessHandle = PI.hProcess;
    PIEProcessId = static_cast<uint32>(PI.dwProcessId);
    bInPIE = true;
    bPendingPIESuspendFlush = true;
    bLookingWithMouse = false;
    SDL_SetRelativeMouseMode(SDL_FALSE);
    SetSceneBgmSuspended(true);
    if (Window)
    {
        const FString PausedTitle = InitParams.WindowTitle + " [PIE 运行中 - 后台渲染已暂停 | 关闭 PIE 或按 Shift+ESC 恢复]";
        SDL_SetWindowTitle(Window, PausedTitle.c_str());
    }
    ShowSceneToast("已启动 PIE（后台编辑器已暂停渲染）");
    UNICORN_LOG(LogTemp, Display, "已启动 PIE 独立运行窗口 (PID=%u, 后台渲染与时钟已暂停, Cmd=%s)", PIEProcessId, CmdArgs.c_str());
#else
    FRenderThread::Get().Flush();
    PIEWorld = EditorWorld->CloneForPIE();
    ActiveWorld = PIEWorld;
    bInPIE = true;
    UNICORN_LOG(LogTemp, Display, "已进入运行 (PIE) 模式");
#endif
}

void UEditorEngine::LaunchExternalGame(const FString& ExeName, const FString& ExtraArgs, const FString& DisplayName)
{
    if (bInPIE || ActiveImportTask) return;
#ifdef _WIN32
    wchar_t ExePathBuf[MAX_PATH]{};
    GetModuleFileNameW(nullptr, ExePathBuf, MAX_PATH);
    const std::filesystem::path GameExePath = std::filesystem::path(ExePathBuf).parent_path() / Utf8ToWide(ExeName);
    if (!std::filesystem::exists(GameExePath))
    {
        ShowSceneToast("启动失败：未找到同目录 " + ExeName);
        UNICORN_LOG(LogTemp, Error, "启动外部游戏失败，未找到: %s", WideToUtf8(GameExePath.wstring()).c_str());
        return;
    }

    FString CmdArgs = "\"" + WideToUtf8(GameExePath.wstring()) + "\"";
    if (!ExtraArgs.empty())
    {
        CmdArgs += " " + ExtraArgs;
    }

    std::wstring CmdWide = Utf8ToWide(CmdArgs);
    const std::wstring WorkDirWide = std::filesystem::current_path().wstring();

    STARTUPINFOW SI{};
    SI.cb = sizeof(SI);
    PROCESS_INFORMATION PI{};
    if (!CreateProcessW(
            GameExePath.c_str(),
            CmdWide.data(),
            nullptr,
            nullptr,
            FALSE,
            0,
            nullptr,
            WorkDirWide.c_str(),
            &SI,
            &PI))
    {
        const DWORD Err = GetLastError();
        ShowSceneToast("启动游戏失败：CreateProcessW 错误 " + std::to_string(Err));
        UNICORN_LOG(LogTemp, Error, "LaunchExternalGame CreateProcessW 失败 (Err=%lu): %s", Err, CmdArgs.c_str());
        return;
    }

    CloseHandle(PI.hThread);
    PIEProcessHandle = PI.hProcess;
    PIEProcessId = static_cast<uint32>(PI.dwProcessId);
    bInPIE = true;
    bPendingPIESuspendFlush = true;
    bLookingWithMouse = false;
    SDL_SetRelativeMouseMode(SDL_FALSE);
    SetSceneBgmSuspended(true);
    if (Window)
    {
        const FString PausedTitle = InitParams.WindowTitle + " [" + DisplayName + " 运行中 - 后台渲染已暂停 | 关闭游戏窗口恢复]";
        SDL_SetWindowTitle(Window, PausedTitle.c_str());
    }
    ShowSceneToast("已启动 " + DisplayName + "（后台编辑器已暂停渲染）");
    UNICORN_LOG(LogTemp, Display, "已从编辑器启动游戏 [%s] (PID=%u, Cmd=%s)", DisplayName.c_str(), PIEProcessId, CmdArgs.c_str());
#else
    (void)ExeName; (void)ExtraArgs; (void)DisplayName;
    ShowSceneToast("当前平台暂未接入外部游戏进程启动");
#endif
}

void UEditorEngine::RestoreEditorAfterPIE()
{
    bPendingPIESuspendFlush = false;
    bLookingWithMouse = false;
    SDL_SetRelativeMouseMode(SDL_FALSE);
    SetSceneBgmSuspended(false);
    if (Window)
    {
        SDL_SetWindowTitle(Window, InitParams.WindowTitle.c_str());
    }

    // Wait for GPU to settle and rebuild swapchain cleanly after child PIE process exits
    FRenderThread::Get().Flush();
    VulkanRHI.FlushRHIThread();
    VulkanRHI.WaitIdle();

    int DrawW = 0;
    int DrawH = 0;
    if (Window)
    {
        SDL_Vulkan_GetDrawableSize(Window, &DrawW, &DrawH);
    }
    if (DrawW > 0 && DrawH > 0 && VulkanRHI.GetViewport())
    {
        ResetAllTransientPools();
        Pipeline.ResetHistoryResources();
        VulkanRHI.GetViewport()->Resize(static_cast<uint32>(DrawW), static_cast<uint32>(DrawH));
    }
    bPendingPIESwapchainRecreate = false;

    if (bImGuiInitialized)
    {
        ImGuiIO& IO = ImGui::GetIO();
        IO.ClearInputKeys();
        for (int i = 0; i < IM_ARRAYSIZE(IO.MouseDown); ++i)
        {
            IO.MouseDown[i] = false;
        }
    }
}

bool UEditorEngine::ShouldSuspendMainLoop()
{
#ifdef _WIN32
    if (bRequestEnterPIE && !bInPIE)
    {
        bRequestEnterPIE = false;
        FRenderThread::Get().Flush();
        VulkanRHI.FlushRHIThread();
        VulkanRHI.WaitIdle();
        EnterPIE();
    }
    if (bRequestLaunchGame && !bInPIE)
    {
        bRequestLaunchGame = false;
        FRenderThread::Get().Flush();
        VulkanRHI.FlushRHIThread();
        VulkanRHI.WaitIdle();
        LaunchExternalGame(PendingGameExeName, PendingGameArgs, PendingGameDisplayName);
    }
    if (!bInPIE)
    {
        return false;
    }
    PollPIEProcess();
    if (!bInPIE)
    {
        return false;
    }
    if (bPendingPIESuspendFlush)
    {
        FRenderThread::Get().Flush();
        VulkanRHI.FlushRHIThread();
        VulkanRHI.WaitIdle();
        bPendingPIESuspendFlush = false;
        UNICORN_LOG(LogTemp, Display, "PIE 运行中：后台编辑器 GPU 已刷新并暂停渲染");
    }
    return true;
#else
    return false;
#endif
}

void UEditorEngine::PollPIEProcess()
{
#ifdef _WIN32
    if (!bInPIE || !PIEProcessHandle) return;
    if (WaitForSingleObject(static_cast<HANDLE>(PIEProcessHandle), 0) == WAIT_OBJECT_0)
    {
        CloseHandle(static_cast<HANDLE>(PIEProcessHandle));
        PIEProcessHandle = nullptr;
        PIEProcessId = 0;
        bInPIE = false;
        if (!PIESnapshotPath.empty())
        {
            std::error_code EC;
            std::filesystem::remove(PIESnapshotPath, EC);
            PIESnapshotPath.clear();
        }
        RestoreEditorAfterPIE();
        ShowSceneToast("PIE 已关闭，编辑器已从暂停时刻恢复");
        UNICORN_LOG(LogTemp, Display, "PIE 独立窗口进程已退出，编辑器从暂停时刻恢复渲染");
    }
#endif
}

void UEditorEngine::ExitPIE()
{
    if (!bInPIE) return;
#ifdef _WIN32
    if (PIEProcessHandle)
    {
        HANDLE Proc = static_cast<HANDLE>(PIEProcessHandle);
        if (WaitForSingleObject(Proc, 0) != WAIT_OBJECT_0)
        {
            FPieCloseCtx Ctx{ static_cast<DWORD>(PIEProcessId) };
            EnumWindows(EnumClosePieWindowProc, reinterpret_cast<LPARAM>(&Ctx));
            if (WaitForSingleObject(Proc, 1500) != WAIT_OBJECT_0)
            {
                TerminateProcess(Proc, 0);
                WaitForSingleObject(Proc, 500);
            }
        }
        CloseHandle(Proc);
        PIEProcessHandle = nullptr;
        PIEProcessId = 0;
    }
    if (!PIESnapshotPath.empty())
    {
        std::error_code EC;
        std::filesystem::remove(PIESnapshotPath, EC);
        PIESnapshotPath.clear();
    }
    bInPIE = false;
    RestoreEditorAfterPIE();
    ShowSceneToast("已停止 PIE，编辑器已从暂停时刻恢复");
    UNICORN_LOG(LogTemp, Display, "已停止 PIE 独立运行窗口，编辑器从暂停时刻恢复渲染");
#else
    FRenderThread::Get().Flush();
    ActiveWorld = EditorWorld;
    if (PIEWorld)
    {
        PIEWorld->ClearGPUResources();
        PIEWorld.reset();
    }
    bInPIE = false;
    UNICORN_LOG(LogTemp, Display, "已退出运行 (PIE) 模式并恢复编辑世界");
#endif
}

void UEditorEngine::ShowSceneToast(const FString& Message)
{
    SceneStatusToast = Message;
    SceneStatusToastTimer = 3.5f;
}

bool UEditorEngine::OpenSceneFile(const FString& Path)
{
    if (Path.empty()) return false;
    if (ActiveImportTask)
    {
        ShowSceneToast("正在导入场景，请等待当前导入完成...");
        return false;
    }
    if (bInPIE) ExitPIE();
    SetSceneBgmSuspended(true);

    // Clear console and stop current scene rendering before spawning background workers
    ClearConsole();
    FRenderThread::Get().Flush();
    VulkanRHI.FlushRHIThread();
    VulkanRHI.WaitIdle();
    bLookingWithMouse = false;
    SDL_SetRelativeMouseMode(SDL_FALSE);

    auto Task = std::make_unique<FAsyncImportTask>();
    Task->Progress = std::make_shared<FSceneImportProgress>();
    Task->SourcePath = Path;
    Task->bIsModelImport = false;
    Task->StartTime = std::chrono::steady_clock::now();
    Task->Progress->Reset(
        std::filesystem::path(Path).filename().string(),
        "",
        std::max<uint32>(1u, FTaskGraph::Get().GetNumWorkers()));
    Task->Progress->BeginStage(ESceneImportStage::ParsingScene, 1, "", std::filesystem::path(Path).filename().string());

    FAsyncImportTask* RawTask = Task.get();
    Task->CoordinatorThread = std::thread([RawTask, Path]()
    {
        SetCurrentThreadName("SceneImportCoordinator");
        auto NewWorld = std::make_shared<UWorld>();
        const bool bOk = NewWorld->PrepareSceneFromFileCPU(Path, RawTask->Progress.get());
        if (bOk && !RawTask->Progress->IsCancelled())
        {
            RawTask->PendingWorld = std::move(NewWorld);
            RawTask->bCpuSucceeded.store(true, std::memory_order_release);
        }
        else
        {
            if (RawTask->Progress && RawTask->Progress->IsCancelled())
            {
                RawTask->Progress->MarkCancelledRemaining();
            }
            RawTask->bCpuSucceeded.store(false, std::memory_order_release);
        }
        RawTask->bCpuFinished.store(true, std::memory_order_release);
    });

    ActiveImportTask = std::move(Task);
    return true;
}

bool UEditorEngine::ImportModelAsNewScene(const FString& ModelPath)
{
    if (ModelPath.empty()) return false;
    if (ActiveImportTask)
    {
        ShowSceneToast("正在导入场景，请等待当前导入完成...");
        return false;
    }
    if (bInPIE) ExitPIE();
    SetSceneBgmSuspended(true);

    // Clear console and stop current scene rendering before spawning background workers
    ClearConsole();
    FRenderThread::Get().Flush();
    VulkanRHI.FlushRHIThread();
    VulkanRHI.WaitIdle();
    bLookingWithMouse = false;
    SDL_SetRelativeMouseMode(SDL_FALSE);

    auto Task = std::make_unique<FAsyncImportTask>();
    Task->Progress = std::make_shared<FSceneImportProgress>();
    Task->SourcePath = ModelPath;
    Task->bIsModelImport = true;
    Task->StartTime = std::chrono::steady_clock::now();
    Task->Progress->Reset(
        std::filesystem::path(ModelPath).filename().string(),
        "",
        std::max<uint32>(1u, FTaskGraph::Get().GetNumWorkers()));
    Task->Progress->SkipStage(ESceneImportStage::ParsingScene, "直接导入模型，已跳过");

    FAsyncImportTask* RawTask = Task.get();
    Task->CoordinatorThread = std::thread([RawTask, ModelPath]()
    {
        SetCurrentThreadName("SceneImportCoordinator");
        auto NewWorld = std::make_shared<UWorld>();
        const bool bOk = NewWorld->PrepareStaticMeshSceneCPU(ModelPath, 1, 16, "", RawTask->Progress.get());
        if (bOk && !RawTask->Progress->IsCancelled())
        {
            RawTask->PendingWorld = std::move(NewWorld);
            RawTask->bCpuSucceeded.store(true, std::memory_order_release);
        }
        else
        {
            if (RawTask->Progress && RawTask->Progress->IsCancelled())
            {
                RawTask->Progress->MarkCancelledRemaining();
            }
            RawTask->bCpuSucceeded.store(false, std::memory_order_release);
        }
        RawTask->bCpuFinished.store(true, std::memory_order_release);
    });

    ActiveImportTask = std::move(Task);
    return true;
}

void UEditorEngine::PollAsyncSceneImport()
{
    if (!ActiveImportTask)
    {
        return;
    }
    if (!ActiveImportTask->bCpuFinished.load(std::memory_order_acquire))
    {
        return;
    }

    if (ActiveImportTask->CoordinatorThread.joinable())
    {
        ActiveImportTask->CoordinatorThread.join();
    }

    const FString FileName = std::filesystem::path(ActiveImportTask->SourcePath).filename().string();
    if (!ActiveImportTask->bCpuSucceeded.load(std::memory_order_acquire) ||
        (ActiveImportTask->Progress && ActiveImportTask->Progress->IsCancelled()) ||
        !ActiveImportTask->PendingWorld)
    {
        const bool bCancelled = ActiveImportTask->Progress && ActiveImportTask->Progress->IsCancelled();
        ShowSceneToast(bCancelled
            ? ("已取消导入: " + FileName)
            : ((ActiveImportTask->bIsModelImport ? "导入模型失败: " : "打开场景失败: ") + ActiveImportTask->SourcePath));
        ActiveImportTask.reset();
        SetSceneBgmSuspended(false);
        return;
    }

    // Time-sliced non-blocking GPU commit state machine
    if (ActiveImportTask->GpuState == EGpuCommitState::NotStarted)
    {
        FRenderThread::Get().Flush();
        VulkanRHI.FlushRHIThread();
        VulkanRHI.WaitIdle();
        ActiveImportTask->PendingWorld->BeginCommitToGPU(VulkanRHI, ActiveImportTask->Progress.get());
        ActiveImportTask->GpuState = EGpuCommitState::Uploading;
        return;
    }

    if (ActiveImportTask->GpuState == EGpuCommitState::Uploading)
    {
        FRenderThread::Get().Flush();
        VulkanRHI.FlushRHIThread();
        const bool bDone = ActiveImportTask->PendingWorld->StepCommitToGPU(
            VulkanRHI, 12.0, ActiveImportTask->Progress.get());
        if (bDone)
        {
            ActiveImportTask->Progress->BeginStage(ESceneImportStage::Finalizing, 1, "", FileName);
            ActiveImportTask->GpuState = EGpuCommitState::Finalizing;
        }
        return;
    }

    if (ActiveImportTask->GpuState == EGpuCommitState::Finalizing)
    {
        FRenderThread::Get().Flush();
        VulkanRHI.FlushRHIThread();
        VulkanRHI.WaitIdle();
        GPUScene.Shutdown();
        if (EditorWorld) EditorWorld->ClearGPUResources();
        StopSceneBGM();
        EditorWorld = ActiveImportTask->PendingWorld;
        ActiveWorld = EditorWorld;
        UpdateSceneBGM(ActiveWorld.get());
        GPUScene.UploadFromScene(VulkanRHI, ActiveWorld->Scene);
        Pipeline.ResetHistoryResources();
        ResetAllTransientPools();
        VulkanRHI.FlushDeferredDeletions(true);
        OutlinerPanel.SelectedNodeId = 0;

        ActiveImportTask->Progress->CompleteStage(ESceneImportStage::Finalizing, "管线就绪");
        ActiveImportTask->Progress->LogSummary();
        ActiveImportTask->CompletedTime = std::chrono::steady_clock::now();
        ActiveImportTask->GpuState = EGpuCommitState::CompletedHold;
        return;
    }

    // Brief 0.35s hold so the user sees all 10 stage progress bars turn 100% green, then auto-close
    const float HoldSec = std::chrono::duration<float>(
        std::chrono::steady_clock::now() - ActiveImportTask->CompletedTime).count();
    if (HoldSec >= 0.35f)
    {
        ShowSceneToast((ActiveImportTask->bIsModelImport ? "已导入模型为新场景: " : "已打开场景: ") + FileName);
        ActiveImportTask.reset();
        SetSceneBgmSuspended(false);
    }
}

bool UEditorEngine::SaveCurrentScene(const FString& TargetPath)
{
    if (!ActiveWorld || TargetPath.empty()) return false;
    const bool bOk = ActiveWorld->SaveSceneToFile(TargetPath);
    ShowSceneToast(bOk
        ? ("已保存场景: " + std::filesystem::path(TargetPath).filename().string())
        : "保存场景失败");
    return bOk;
}

bool UEditorEngine::HandleEvent(const SDL_Event& Ev)
{
    if (Ev.type == SDL_QUIT)
    {
        bRunning = false;
        return true;
    }
#ifdef _WIN32
    if (bInPIE)
    {
        if (Ev.type == SDL_WINDOWEVENT && Ev.window.event == SDL_WINDOWEVENT_SIZE_CHANGED)
        {
            bPendingPIESwapchainRecreate = true;
            return true;
        }
        if (Ev.type == SDL_KEYDOWN && Ev.key.keysym.sym == SDLK_ESCAPE && (Ev.key.keysym.mod & KMOD_SHIFT) != 0)
        {
            ExitPIE();
        }
        return true;
    }
#endif
    if (Ev.type == SDL_KEYDOWN && Ev.key.keysym.sym == SDLK_TAB && Ev.key.repeat == 0 && !ActiveImportTask)
    {
        const bool bTypingText = bImGuiInitialized && ImGui::GetIO().WantTextInput;
        if (!bTypingText)
        {
            bDeveloperMode = !bDeveloperMode;
            if (!bDeveloperMode)
            {
                bPendingFreezeCapture = false;
                ClearPassSnapshots();
                FThreadTimelineProfiler::Get().SetEnabled(false);
                CachedStageStats.clear();
            }
            return true;
        }
    }
    if (Ev.type == SDL_KEYDOWN && Ev.key.keysym.sym == SDLK_SPACE && Ev.key.repeat == 0 && !ActiveImportTask && ActiveWorld)
    {
        const bool bTypingText = bImGuiInitialized && ImGui::GetIO().WantTextInput;
        if (!bTypingText)
        {
            auto& Seq = ActiveWorld->AnimationSequence;
            bool bResetFromEnd = false;
            if (!Seq.bPlaying && !Seq.bLoop && Seq.Duration > 0.0f && Seq.CurrentTime >= Seq.Duration - 1e-3f)
            {
                Seq.CurrentTime = 0.0f;
                bResetFromEnd = true;
            }
            Seq.bPlaying = !Seq.bPlaying;
            SyncSceneBGMWithSequence(ActiveWorld.get(), bResetFromEnd);
            ShowSceneToast(Seq.bPlaying ? "动画序列：已播放 (Space)" : "动画序列：已暂停 (Space)");
            return true;
        }
    }
    if (bImGuiInitialized)
    {
        ImGui_ImplSDL2_ProcessEvent(&Ev);
    }
    if (Ev.type == SDL_KEYDOWN && Ev.key.keysym.sym == SDLK_ESCAPE && !bInPIE)
    {
        // Strict topmost-layer ESC handling: exit editor only when no overlay/modal/profiler/preview is open
        if (bImGuiInitialized && ImGui::GetIO().WantTextInput)
        {
            return true;
        }
        if (bShowExportModal)
        {
            if (!ExportProgress.bRunning.load())
            {
                bShowExportModal = false;
            }
            return true;
        }
        if (bImGuiInitialized && ImGui::IsPopupOpen(nullptr, ImGuiPopupFlags_AnyPopupId))
        {
            return true;
        }
        if (bDeveloperMode && ProfilerPanel.IsTextureViewerOpen())
        {
            ProfilerPanel.CloseTextureViewer();
            return true;
        }
        if (bDeveloperMode)
        {
            bDeveloperMode = false;
            bPendingFreezeCapture = false;
            ClearPassSnapshots();
            FThreadTimelineProfiler::Get().SetEnabled(false);
            CachedStageStats.clear();
            return true;
        }
        if (InspectSelection.IsActive())
        {
            InspectSelection.Clear();
            return true;
        }
        bRunning = false;
        return true;
    }
    if (Ev.type == SDL_WINDOWEVENT && Ev.window.event == SDL_WINDOWEVENT_SIZE_CHANGED)
    {
        return UEngine::HandleEvent(Ev);
    }
    if (Ev.type == SDL_MOUSEBUTTONDOWN && Ev.button.button == SDL_BUTTON_RIGHT && bViewportHovered && !bGizmoActive)
    {
        bLookingWithMouse = true;
        SDL_SetRelativeMouseMode(SDL_TRUE);
    }
    else if (Ev.type == SDL_MOUSEBUTTONUP && Ev.button.button == SDL_BUTTON_RIGHT)
    {
        bLookingWithMouse = false;
        SDL_SetRelativeMouseMode(SDL_FALSE);
    }
    else if (Ev.type == SDL_MOUSEMOTION && bLookingWithMouse && ActiveWorld)
    {
        constexpr float Sensitivity = 0.14f;
        ActiveWorld->Camera.YawDeg += static_cast<float>(Ev.motion.xrel) * Sensitivity;
        ActiveWorld->Camera.PitchDeg = std::clamp(ActiveWorld->Camera.PitchDeg - static_cast<float>(Ev.motion.yrel) * Sensitivity, -85.0f, 85.0f);
        ActiveWorld->SyncCameraToNode();
    }
    else if (Ev.type == SDL_MOUSEWHEEL && ActiveWorld && !ActiveImportTask && (bLookingWithMouse || bViewportHovered))
    {
        const float WheelDelta = (Ev.wheel.direction == SDL_MOUSEWHEEL_FLIPPED)
            ? -static_cast<float>(Ev.wheel.y)
            : static_cast<float>(Ev.wheel.y);
        ActiveWorld->Camera.AdjustMoveSpeedByWheel(WheelDelta);
    }
    return false;
}

void UEditorEngine::BuildEditorUI(float DeltaSec, const FSceneView& SceneView)
{
    if (DeltaSec > 1e-4f)
    {
        SmoothedFps = SmoothedFps * 0.90f + (1.0f / DeltaSec) * 0.10f;
    }
    if (SceneStatusToastTimer > 0.0f)
    {
        SceneStatusToastTimer = std::max(0.0f, SceneStatusToastTimer - DeltaSec);
    }

    ImGui_ImplVulkan_NewFrame();
    ImGui_ImplSDL2_NewFrame();
    ImGui::NewFrame();

    const ImGuiViewport* MainVP = ImGui::GetMainViewport();
    ImGui::SetNextWindowPos(MainVP->WorkPos);
    ImGui::SetNextWindowSize(MainVP->WorkSize);
    ImGui::SetNextWindowViewport(MainVP->ID);

    ImGuiWindowFlags DockHostFlags =
        ImGuiWindowFlags_MenuBar | ImGuiWindowFlags_NoDocking |
        ImGuiWindowFlags_NoTitleBar | ImGuiWindowFlags_NoCollapse |
        ImGuiWindowFlags_NoResize | ImGuiWindowFlags_NoMove |
        ImGuiWindowFlags_NoBringToFrontOnFocus | ImGuiWindowFlags_NoNavFocus;

    ImGui::PushStyleVar(ImGuiStyleVar_WindowRounding, 0.0f);
    ImGui::PushStyleVar(ImGuiStyleVar_WindowPadding, ImVec2(0.0f, 0.0f));
    ImGui::Begin("##UnicornDockHost", nullptr, DockHostFlags);
    ImGui::PopStyleVar(2);

    const FString DefaultGraphPath = FPaths::ContentDir() + "/Engine/RenderGraphs/Default.ugraph";
    auto TriggerOpenScene = [&]()
    {
        const bool bWasBgmSuspended = bBgmSuspended;
        SetSceneBgmSuspended(true);
        bool bStarted = false;
#ifdef _WIN32
        FString Chosen;
        const FString InitDir = (ActiveWorld && !ActiveWorld->SceneDirectory.empty()) ? ActiveWorld->SceneDirectory : FPaths::ScenesDir();
        if (ShowOpenFileDialog(L"Unicorn 场景 (*.uscene)\0*.uscene\0所有文件 (*.*)\0*.*\0\0", InitDir, Chosen))
        {
            bStarted = OpenSceneFile(Chosen);
        }
#else
        FString Chosen;
        const FString InitDir = (ActiveWorld && !ActiveWorld->SceneDirectory.empty()) ? ActiveWorld->SceneDirectory : FPaths::ScenesDir();
        if (RunZenityFileDialog({ "--file-selection", "--title=Open Scene", "--filename=" + InitDir + "/", "--file-filter=*.uscene" }, Chosen))
        {
            bStarted = OpenSceneFile(Chosen);
        }
        else
        {
            ShowSceneToast("Linux 文件选择器不可用（请安装 zenity 或通过 --scene 启动）");
        }
#endif
        if (!bStarted && !bWasBgmSuspended)
        {
            SetSceneBgmSuspended(false);
        }
    };
    auto TriggerImportModel = [&]()
    {
        const bool bWasBgmSuspended = bBgmSuspended;
        SetSceneBgmSuspended(true);
        bool bStarted = false;
#ifdef _WIN32
        FString Chosen;
        if (ShowOpenFileDialog(L"3D 模型 (*.gltf;*.glb;*.fbx;*.obj;*.dae)\0*.gltf;*.glb;*.fbx;*.obj;*.dae\0所有文件 (*.*)\0*.*\0\0", FPaths::ScenesDir(), Chosen))
        {
            bStarted = ImportModelAsNewScene(Chosen);
        }
#else
        FString Chosen;
        if (RunZenityFileDialog({ "--file-selection", "--title=Import Model", "--filename=" + FPaths::ScenesDir() + "/", "--file-filter=*.gltf *.glb *.fbx *.obj *.dae" }, Chosen))
        {
            bStarted = ImportModelAsNewScene(Chosen);
        }
        else
        {
            ShowSceneToast("Linux 文件选择器不可用（请安装 zenity 或通过 --model 启动）");
        }
#endif
        if (!bStarted && !bWasBgmSuspended)
        {
            SetSceneBgmSuspended(false);
        }
    };
    auto TriggerSaveSceneAs = [&]()
    {
#ifdef _WIN32
        FString Chosen;
        const FString InitDir = (ActiveWorld && !ActiveWorld->SceneDirectory.empty()) ? ActiveWorld->SceneDirectory : FPaths::ScenesDir();
        const FString DefName = (ActiveWorld && !ActiveWorld->SceneFilePath.empty())
            ? std::filesystem::path(ActiveWorld->SceneFilePath).filename().string()
            : "NewScene.uscene";
        if (ShowSaveFileDialog(L"Unicorn 场景 (*.uscene)\0*.uscene\0\0", L"uscene", InitDir, DefName, Chosen))
        {
            SaveCurrentScene(Chosen);
        }
#else
        FString Chosen;
        const FString InitDir = (ActiveWorld && !ActiveWorld->SceneDirectory.empty()) ? ActiveWorld->SceneDirectory : FPaths::ScenesDir();
        const FString DefName = (ActiveWorld && !ActiveWorld->SceneFilePath.empty())
            ? std::filesystem::path(ActiveWorld->SceneFilePath).filename().string()
            : "NewScene.uscene";
        if (RunZenityFileDialog({ "--file-selection", "--save", "--confirm-overwrite", "--title=Save Scene", "--filename=" + InitDir + "/" + DefName }, Chosen))
        {
            SaveCurrentScene(Chosen);
        }
        else
        {
            ShowSceneToast("Linux 文件选择器不可用（请安装 zenity）");
        }
#endif
    };
    auto TriggerSaveScene = [&]()
    {
        if (ActiveWorld && !ActiveWorld->SceneFilePath.empty())
        {
            SaveCurrentScene(ActiveWorld->SceneFilePath);
        }
        else
        {
            TriggerSaveSceneAs();
        }
    };

    if (ImGui::BeginMenuBar())
    {
        if (ImGui::BeginMenu(LOCTEXT("Menu_File", "文件").ToString().c_str()))
        {
            if (ImGui::MenuItem("打开场景 (.uscene)...", "Ctrl+O"))
                TriggerOpenScene();
            if (ImGui::MenuItem("导入模型为新场景..."))
                TriggerImportModel();
            if (ImGui::MenuItem("保存场景", "Ctrl+S"))
                TriggerSaveScene();
            if (ImGui::MenuItem("场景另存为 (.uscene)..."))
                TriggerSaveSceneAs();
            if (ImGui::MenuItem("导出游戏..."))
            {
                bShowExportModal = true;
                if (ExportOutputDirBuf[0] == '\0')
                {
                    const FString DefaultOut = FPaths::ProjectDir() + "/Exports";
                    std::snprintf(ExportOutputDirBuf, sizeof(ExportOutputDirBuf), "%s", DefaultOut.c_str());
                }
                if (ExportConfig.ScenePath.empty() && ActiveWorld)
                {
                    ExportConfig.ScenePath = ActiveWorld->SceneFilePath;
                }
            }
            ImGui::Separator();
            if (ImGui::MenuItem(LOCTEXT("Menu_SaveGraph", "保存特效图 (.ugraph)").ToString().c_str()))
                Pipeline.SaveGraphAsset(DefaultGraphPath);
            if (ImGui::MenuItem(LOCTEXT("Menu_ReloadGraph", "重新加载特效图").ToString().c_str()))
                Pipeline.LoadGraphAsset(DefaultGraphPath);
            if (ImGui::MenuItem(LOCTEXT("Menu_ResetGraph", "恢复默认管线").ToString().c_str()))
                Pipeline.ResetDefaultGraph();
            ImGui::Separator();
            if (ImGui::MenuItem(LOCTEXT("Menu_Exit", "退出").ToString().c_str()))
                bRunning = false;
            ImGui::EndMenu();
        }
        if (ImGui::BeginMenu(LOCTEXT("Menu_Language", "语言").ToString().c_str()))
        {
            auto& Loc = FLocalizationManager::Get();
            if (ImGui::MenuItem("简体中文 (zh-CN)", nullptr, Loc.GetCurrentCulture() == "zh-CN"))
                Loc.SetCulture("zh-CN");
            if (ImGui::MenuItem("English (en-US)", nullptr, Loc.GetCurrentCulture() == "en-US"))
                Loc.SetCulture("en-US");
            ImGui::EndMenu();
        }
        if (ImGui::BeginMenu(LOCTEXT("Menu_View", "视图").ToString().c_str()))
        {
            ImGui::MenuItem("显示视口几何统计 HUD", nullptr, &bShowSceneStatsHud);
            if (ImGui::MenuItem("开发者模式 / 性能剖析器 (Tab)", nullptr, &bDeveloperMode))
            {
                if (!bDeveloperMode)
                {
                    bPendingFreezeCapture = false;
                    ClearPassSnapshots();
                    FThreadTimelineProfiler::Get().SetEnabled(false);
                    CachedStageStats.clear();
                }
                else
                {
                    bRequestFocusProfilerTimeline = true;
                }
            }
            ImGui::Separator();
            if (ImGui::BeginMenu("界面画风 (Theme)"))
            {
                const auto CurTheme = EditorUI::GetEditorUiTheme();
                auto ThemeItem = [&](const char* Name, EditorUI::EEditorUiTheme T)
                {
                    if (ImGui::MenuItem(Name, nullptr, CurTheme == T))
                    {
                        EditorUI::SetEditorUiTheme(T);
                        EditorUI::UpdateNativeWindowChrome(Window);
                    }
                };
                ThemeItem("黑曜石深色 (Obsidian 默认)", EditorUI::EEditorUiTheme::Obsidian);
                ThemeItem("Castorice 月夜 (Suzu)", EditorUI::EEditorUiTheme::CastoriceMoon);
                ThemeItem("青灰深空 (Suzu Dark)", EditorUI::EEditorUiTheme::SuzuDark);
                ThemeItem("高对比度 (High Contrast)", EditorUI::EEditorUiTheme::HighContrast);
                ImGui::EndMenu();
            }
            if (ImGui::BeginMenu("界面密度 (Density)"))
            {
                const auto CurDen = EditorUI::GetEditorUiDensity();
                if (ImGui::MenuItem("标准 (Regular)", nullptr, CurDen == EditorUI::EEditorUiDensity::Regular))
                    EditorUI::SetEditorUiDensity(EditorUI::EEditorUiDensity::Regular);
                if (ImGui::MenuItem("紧凑 (Compact)", nullptr, CurDen == EditorUI::EEditorUiDensity::Compact))
                    EditorUI::SetEditorUiDensity(EditorUI::EEditorUiDensity::Compact);
                ImGui::EndMenu();
            }
            ImGui::EndMenu();
        }
        if (ImGui::BeginMenu("游戏"))
        {
            if (ImGui::MenuItem("启动《四层领域：言灵博弈》（全屏）", nullptr, false, !bInPIE))
            {
                PendingGameExeName = "FourTiersGame.exe";
                PendingGameArgs = "";
                PendingGameDisplayName = "《四层领域：言灵博弈》";
                bRequestLaunchGame = true;
            }
            if (ImGui::MenuItem("启动《四层领域：言灵博弈》（新手教程）", nullptr, false, !bInPIE))
            {
                PendingGameExeName = "FourTiersGame.exe";
                PendingGameArgs = "--skip-splash --start-screen tutorial";
                PendingGameDisplayName = "《四层领域》新手教程";
                bRequestLaunchGame = true;
            }
            if (ImGui::MenuItem("启动《四层领域：言灵博弈》（窗口化 1280×720）", nullptr, false, !bInPIE))
            {
                PendingGameExeName = "FourTiersGame.exe";
                PendingGameArgs = "--windowed --width 1280 --height 720";
                PendingGameDisplayName = "《四层领域》（窗口）";
                bRequestLaunchGame = true;
            }
            ImGui::Separator();
            if (ImGui::MenuItem("打开《四层领域》竞技场场景 (.uscene)", nullptr, false, !bInPIE && !ActiveImportTask))
            {
                const FString ArenaPath = FPaths::GamesDir() + "/FourTiers/Content/Scenes/Arena_FourTiers.uscene";
                OpenSceneFile(ArenaPath);
            }
            ImGui::EndMenu();
        }
        ImGui::Separator();
        if (!bInPIE)
        {
            const ImVec2 PlayPos = ImGui::GetCursorScreenPos();
            const float PlayH = ImGui::GetFrameHeight();
            const FString PlayText = LOCTEXT("Toolbar_PlayPIE", "运行 (PIE)").ToString();
            ImGui::PushStyleColor(ImGuiCol_Button, EditorUI::UiHexRGBA(0x10B981));
            ImGui::PushStyleColor(ImGuiCol_ButtonHovered, EditorUI::UiHexRGBA(0x34D399));
            ImGui::PushStyleColor(ImGuiCol_ButtonActive, EditorUI::UiHexRGBA(0x059669));
            ImGui::PushStyleColor(ImGuiCol_Border, EditorUI::UiHexRGBA(0x34D399, 0.45f));
            ImGui::PushStyleColor(ImGuiCol_Text, ImVec4(1.0f, 1.0f, 1.0f, 1.0f));
            ImGui::PushStyleVar(ImGuiStyleVar_FramePadding, ImVec2(22.0f * EditorUI::GetEditorUiScale(), 2.0f));
            const bool bPlayClicked = ImGui::SmallButton(PlayText.c_str());
            ImGui::PopStyleVar();
            ImGui::PopStyleColor(5);
            EditorUI::DrawIcon(EditorUI::EEditorIcon::Play, ImVec2(PlayPos.x + 11.0f * EditorUI::GetEditorUiScale(), PlayPos.y + PlayH * 0.44f), IM_COL32(255, 255, 255, 255), 11.5f * EditorUI::GetEditorUiScale());
            if (bPlayClicked) bRequestEnterPIE = true;

            ImGui::SameLine();
            ImGui::PushStyleColor(ImGuiCol_Button, EditorUI::UiHexRGBA(0x1D4ED8));
            ImGui::PushStyleColor(ImGuiCol_ButtonHovered, EditorUI::UiHexRGBA(0x2563EB));
            ImGui::PushStyleColor(ImGuiCol_ButtonActive, EditorUI::UiHexRGBA(0x1E40AF));
            ImGui::PushStyleColor(ImGuiCol_Border, EditorUI::UiHexRGBA(0x3B82F6, 0.55f));
            ImGui::PushStyleColor(ImGuiCol_Text, ImVec4(1.0f, 1.0f, 1.0f, 1.0f));
            if (ImGui::SmallButton("启动游戏"))
            {
                PendingGameExeName = "FourTiersGame.exe";
                PendingGameArgs = "";
                PendingGameDisplayName = "《四层领域：言灵博弈》";
                bRequestLaunchGame = true;
            }
            ImGui::PopStyleColor(5);
        }
        else
        {
            ImGui::PushStyleColor(ImGuiCol_Button, EditorUI::UiHexRGBA(0xDC2626));
            ImGui::PushStyleColor(ImGuiCol_ButtonHovered, EditorUI::UiHexRGBA(0xEF4444));
            ImGui::PushStyleColor(ImGuiCol_Text, ImVec4(1.0f, 1.0f, 1.0f, 1.0f));
            if (ImGui::SmallButton(LOCTEXT("Toolbar_StopPIE", "停止 (PIE)").ToString().c_str()))
                ExitPIE();
            ImGui::PopStyleColor(3);
            ImGui::SameLine();
            ImGui::TextColored(EditorUI::UiHexRGBA(0x34D399), "PIE 独立窗口运行中...");
        }
        // Top toolbar render resolution preset selector (5 tiers)
        {
            ImGui::Separator();
            static const char* PresetLabels[] = { "适应视口", "720P", "1080P", "2K", "4K" };
            static const char* PresetMenuLabels[] = {
                "适应视口 (自动匹配)",
                "720P (1280×720)",
                "1080P (1920×1080)",
                "2K (2560×1440)",
                "4K (3840×2160)"
            };
            const int CurIdx = static_cast<int>(RenderResPreset);
            const FString MenuLabel = FString("分辨率: ") + PresetLabels[CurIdx] + "###RenderResMenu";
            if (ImGui::BeginMenu(MenuLabel.c_str()))
            {
                for (int i = 0; i < 5; ++i)
                {
                    if (ImGui::MenuItem(PresetMenuLabels[i], nullptr, i == CurIdx))
                    {
                        if (i != CurIdx)
                        {
                            RenderResPreset = static_cast<EEditorRenderResolutionPreset>(i);
                            bRenderResPresetDirty = true;
                            ShowSceneToast(FString("渲染分辨率已切换至: ") + PresetMenuLabels[i]);
                        }
                    }
                }
                ImGui::EndMenu();
            }
        }

        if (SceneStatusToastTimer > 0.0f && !SceneStatusToast.empty())
        {
            ImGui::SameLine();
            ImGui::TextColored(EditorUI::UiHexRGBA(0x38BDF8), "  |  %s", SceneStatusToast.c_str());
        }

        // Right-aligned live status readout matching Reference 1 top-right corner
        {
            const float FrameMs = (SmoothedFps > 0.1f) ? (1000.0f / SmoothedFps) : 0.0f;
            char StatusBuf[96]{};
            std::snprintf(StatusBuf, sizeof(StatusBuf), "%.0f FPS  |  %.1f ms  |  %dx%d",
                SmoothedFps, FrameMs, ViewportRTSize.X, ViewportRTSize.Y);
            const auto& UiStyle = EditorUI::GetEditorUiStyle();
            if (UiStyle.Type.Monospace) ImGui::PushFont(UiStyle.Type.Monospace);
            const float SW = ImGui::CalcTextSize(StatusBuf).x + 12.0f;
            const float RightEdge = ImGui::GetWindowPos().x + ImGui::GetWindowWidth();
            if (RightEdge - SW > ImGui::GetCursorScreenPos().x + 40.0f)
            {
                ImGui::SameLine(ImGui::GetWindowWidth() - SW);
                ImGui::TextColored(UiStyle.Colors.TextMuted, "%s", StatusBuf);
            }
            if (UiStyle.Type.Monospace) ImGui::PopFont();
        }
        ImGui::EndMenuBar();
    }

    // Global Ctrl+O / Ctrl+S scene shortcuts
    const ImGuiIO& ShortcutIO = ImGui::GetIO();
    if (!ActiveImportTask && !ShortcutIO.WantTextInput && ShortcutIO.KeyCtrl)
    {
        if (ImGui::IsKeyPressed(ImGuiKey_O, false)) TriggerOpenScene();
        if (ImGui::IsKeyPressed(ImGuiKey_S, false)) TriggerSaveScene();
    }

    const ImGuiID DockID = ImGui::GetID("UnicornEditorDockSpace");
    ImGui::DockSpace(DockID, ImVec2(0.0f, 0.0f));
    if (!bDockLayoutBuilt)
    {
        bDockLayoutBuilt = true;
        ImGui::DockBuilderRemoveNode(DockID);
        ImGui::DockBuilderAddNode(DockID, ImGuiDockNodeFlags_DockSpace);
        ImGui::DockBuilderSetNodeSize(DockID, MainVP->WorkSize);

        ImGuiID MainID = DockID;
        ImGuiID BottomID = ImGui::DockBuilderSplitNode(MainID, ImGuiDir_Down, 0.36f, nullptr, &MainID);
        ImGuiID LeftID = ImGui::DockBuilderSplitNode(MainID, ImGuiDir_Left, 0.17f, nullptr, &MainID);
        ImGuiID RightID = ImGui::DockBuilderSplitNode(MainID, ImGuiDir_Right, 0.23f, nullptr, &MainID);

        ImGui::DockBuilderDockWindow((LOCTEXT("Panel_Outliner", "场景大纲").ToString() + "###OutlinerPanel").c_str(), LeftID);
        ImGui::DockBuilderDockWindow((LOCTEXT("Panel_Viewport", "主视口").ToString() + "###ViewportPanel").c_str(), MainID);
        ImGui::DockBuilderDockWindow((LOCTEXT("Panel_Details", "属性检视器").ToString() + "###DetailsPanel").c_str(), RightID);
        ImGui::DockBuilderDockWindow((LOCTEXT("Panel_RenderGraph", "特效图编辑器").ToString() + "###RenderGraphPanel").c_str(), BottomID);
        ImGui::DockBuilderDockWindow((LOCTEXT("Panel_Sequencer", "动画序列").ToString() + "###SequencerPanel").c_str(), BottomID);
        ImGui::DockBuilderDockWindow((LOCTEXT("Panel_AnimStateMachine", "动画状态机").ToString() + "###AnimStateMachinePanel").c_str(), BottomID);
        ImGui::DockBuilderFinish(DockID);
        bRequestFocusRenderGraph = true;
    }
    ImGui::End();

    const bool bProfilerPaused = ProfilerPanel.IsPaused();
    const bool bProfilerLive = bDeveloperMode && !bProfilerPaused;
    FThreadTimelineProfiler::Get().SetEnabled(bProfilerLive);
    if (bProfilerLive)
    {
        CachedStageStats = Pipeline.GatherStageStats(VulkanRHI, ViewportRTSize);
    }
    else if (!bDeveloperMode)
    {
        CachedStageStats.clear();
    }

    const uint64 TrackedNodeId = OutlinerPanel.SelectedNodeId;
    bool bHadBeforeTransform = false;
    FTransformComponent BeforeTransform;
    if (ActiveWorld && !ActiveWorld->AnimationSequence.bPlaying && TrackedNodeId != 0)
    {
        if (const FSceneNode* N = ActiveWorld->FindNode(TrackedNodeId))
        {
            bHadBeforeTransform = true;
            BeforeTransform = N->Transform;
        }
    }

    const bool bImporting = (ActiveImportTask != nullptr);
    const auto VPRes = ViewportPanel.Draw(
        bImporting ? nullptr : ViewportImGuiDescSet, ViewportRTSize, SmoothedFps, Pipeline, InspectSelection,
        ActiveWorld.get(), OutlinerPanel.SelectedNodeId, SceneView, CachedSceneStats, bShowSceneStatsHud,
        !bImporting, !bLookingWithMouse && !bImporting);
    bViewportHovered = VPRes.bHovered;
    bGizmoActive = VPRes.bGizmoActive;
    switch (RenderResPreset)
    {
    case EEditorRenderResolutionPreset::Res720P:  PendingViewportSize = { 1280, 720 }; break;
    case EEditorRenderResolutionPreset::Res1080P: PendingViewportSize = { 1920, 1080 }; break;
    case EEditorRenderResolutionPreset::Res2K:    PendingViewportSize = { 2560, 1440 }; break;
    case EEditorRenderResolutionPreset::Res4K:    PendingViewportSize = { 3840, 2160 }; break;
    case EEditorRenderResolutionPreset::FitViewport:
    default:
        PendingViewportSize = VPRes.DesiredSize;
        break;
    }

    RenderGraphEditor.Draw(Pipeline, CachedStageStats, ViewportRTSize, InspectSelection);
    bool bFocusDetails = false;
    if (RenderGraphEditor.ConsumeStageClicked(&bFocusDetails))
    {
        InspectorMode = EInspectorMode::RenderStage;
        if (bFocusDetails)
        {
            bRequestFocusDetails = true;
        }
    }

    if (ActiveWorld)
    {
        OutlinerPanel.Draw(*ActiveWorld);
        if (OutlinerPanel.ConsumeNodeClicked())
        {
            InspectorMode = EInspectorMode::SceneNode;
        }
        FString SelectedStage = RenderGraphEditor.GetSelectedStageId();
        DetailsPanel.Draw(*ActiveWorld, Pipeline, GPUScene, OutlinerPanel.SelectedNodeId, SelectedStage, InspectorMode, InspectSelection, bRequestFocusDetails);
        RenderGraphEditor.SetSelectedStageId(SelectedStage);
        bRequestFocusDetails = false;

        const FSceneBgmStatus BgmStatus = GetSceneBgmStatus();
        const auto SeqRes = SequencerPanel.Draw(*ActiveWorld, OutlinerPanel.SelectedNodeId, DeltaSec, &BgmStatus);
        AnimStateMachinePanel.Draw(*ActiveWorld, OutlinerPanel.SelectedNodeId, DeltaSec);
        if (bRequestFocusRenderGraph)
        {
            ImGui::SetWindowFocus((LOCTEXT("Panel_RenderGraph", "特效图编辑器").ToString() + "###RenderGraphPanel").c_str());
            bRequestFocusRenderGraph = false;
        }

        // Global 'K' hotkey inserts/updates a Transform keyframe on the selected node
        const ImGuiIO& IO = ImGui::GetIO();
        if (!IO.WantTextInput && !bLookingWithMouse && ImGui::IsKeyPressed(ImGuiKey_K))
        {
            if (FSceneNode* SelNode = ActiveWorld->FindNode(OutlinerPanel.SelectedNodeId))
            {
                if (SelNode->Type != ESceneNodeType::PostProcessAndGI && SelNode->Type != ESceneNodeType::SkyAtmosphere)
                {
                    if (FTransformTrack* Tr = ActiveWorld->AnimationSequence.FindOrAddTrack(SelNode->Id, SelNode->Name))
                    {
                        Tr->AddOrUpdateKeyframe(ActiveWorld->AnimationSequence.CurrentTime, SelNode->Transform, EKeyInterpMode::SmoothStep);
                    }
                }
            }
        }

        if (SeqRes.bActiveSequenceChanged)
        {
            UpdateSceneBGM(ActiveWorld.get());
            ActiveWorld->AnimationSequence.EvaluateAndApply(*ActiveWorld, ActiveWorld->AnimationSequence.CurrentTime);
            SyncSceneBGMWithSequence(ActiveWorld.get(), /*bUserScrubbed=*/true);
        }
        else if (SeqRes.bSequenceModifiedOrScrubbed)
        {
            ActiveWorld->AnimationSequence.EvaluateAndApply(*ActiveWorld, ActiveWorld->AnimationSequence.CurrentTime);
            SyncSceneBGMWithSequence(ActiveWorld.get(), /*bUserScrubbed=*/true);
        }
        else if (ActiveWorld->AnimationSequence.bAutoKey &&
                 !ActiveWorld->AnimationSequence.bPlaying &&
                 bHadBeforeTransform &&
                 TrackedNodeId == OutlinerPanel.SelectedNodeId)
        {
            if (FSceneNode* N = ActiveWorld->FindNode(TrackedNodeId))
            {
                if (!N->Transform.NearlyEquals(BeforeTransform))
                {
                    if (FTransformTrack* Tr = ActiveWorld->AnimationSequence.FindTrack(TrackedNodeId))
                    {
                        Tr->AddOrUpdateKeyframe(ActiveWorld->AnimationSequence.CurrentTime, N->Transform, EKeyInterpMode::SmoothStep);
                    }
                }
            }
        }
    }
    if (bDeveloperMode)
    {
        auto LookupPreview = [this](const FString& SnapshotKey) -> void*
        {
            if (!PassSnapshotHook) return nullptr;
            return PassSnapshotHook->GetOrCreateImGuiTexId(SnapshotKey, ViewportImGuiSampler);
        };
        auto LookupBuffer = [this](const FString& SnapshotKey, FBufferSnapshotData& OutData) -> bool
        {
            if (!PassSnapshotHook) return false;
            return PassSnapshotHook->ReadBufferSnapshot(SnapshotKey, OutData);
        };
        auto LookupInspect = [this](const FTextureInspectRequest& Req) -> void*
        {
            if (!PassSnapshotHook) return nullptr;
            return PassSnapshotHook->GetOrCreateInspectImGuiTexId(Req, ViewportImGuiSampler);
        };
        auto LookupPixels = [this](const FString& SnapshotKey, FTexturePixelSnapshot& OutPixels) -> bool
        {
            if (!PassSnapshotHook) return false;
            return PassSnapshotHook->ReadTexturePixels(SnapshotKey, OutPixels);
        };
        const FProfilerDrawResult PRes = ProfilerPanel.Draw(
            &bDeveloperMode,
            CachedStageStats,
            CachedSceneStats,
            LastExecutedPasses,
            LastCulledPasses,
            GetTransientPoolPeakBytes(),
            VulkanRHI.GetValidationErrorCount(),
            bRequestFocusProfilerTimeline,
            LastAliasedSavedBytes,
            GPUScene.GetGpuPersistentBytes(),
            LookupPreview,
            LookupBuffer,
            LookupInspect,
            LookupPixels);
        bRequestFocusProfilerTimeline = false;

        if (PRes.bRequestFreezeCapture)
        {
            bPendingFreezeCapture = true;
        }
        if (PRes.bRequestResume)
        {
            bPendingFreezeCapture = false;
            ClearPassSnapshots();
        }
        if (PRes.bRequestClearSnapshots)
        {
            ClearPassSnapshots();
            CachedRequestedBuffers.clear();
        }
        if (!bDeveloperMode)
        {
            bPendingFreezeCapture = false;
            ClearPassSnapshots();
            FThreadTimelineProfiler::Get().SetEnabled(false);
            CachedStageStats.clear();
        }
        else if (!ProfilerPanel.IsPaused())
        {
            CachedExpandedPassKeys = ProfilerPanel.GetExpandedPassKeys();
            CachedRequestedBuffers = ProfilerPanel.GetRequestedBuffers();
        }
    }
    else
    {
        bRequestFocusProfilerTimeline = false;
    }

    if (ActiveImportTask && ActiveImportTask->Progress)
    {
        const float ElapsedSec = std::chrono::duration<float>(
            std::chrono::steady_clock::now() - ActiveImportTask->StartTime).count();
        ImportModal.Draw(ActiveImportTask->Progress.get(), ElapsedSec);
    }

    // M18 Cross-platform Game Export Modal
    if (bShowExportModal)
    {
        ImGui::OpenPopup("导出游戏 (Windows / Android / Web)###GameExportModal");
    }
    if (ImGui::BeginPopupModal("导出游戏 (Windows / Android / Web)###GameExportModal", &bShowExportModal, ImGuiWindowFlags_AlwaysAutoResize))
    {
        const bool bBusy = ExportProgress.bRunning.load();
        int PlatformIdx = static_cast<int>(ExportConfig.Platform);
        const char* PlatformItems[] = { "Windows (.exe 独立包)", "Android (Gradle/NDK 工程模板 [未实现 APK])", "Web (静态网格 WebGPU 预览页 [非 WASM])" };
        ImGui::BeginDisabled(bBusy);
        if (ImGui::Combo("目标平台", &PlatformIdx, PlatformItems, 3))
        {
            ExportConfig.Platform = static_cast<EExportPlatform>(PlatformIdx);
        }
        int QualityIdx = static_cast<int>(ExportConfig.QualityPreset);
        const char* QualityItems[] = { "低 (Low)", "中 (Medium)", "高 (High)" };
        if (ImGui::Combo("画质预设", &QualityIdx, QualityItems, 3))
        {
            ExportConfig.QualityPreset = static_cast<EExportQualityPreset>(QualityIdx);
        }
        ImGui::InputText("游戏名称", ExportGameNameBuf, sizeof(ExportGameNameBuf));
        ImGui::InputText("输出目录", ExportOutputDirBuf, sizeof(ExportOutputDirBuf));
        ImGui::InputText("自定义图标 (.ico)", ExportIconPathBuf, sizeof(ExportIconPathBuf));
        int Res[2] = { static_cast<int>(ExportConfig.Width), static_cast<int>(ExportConfig.Height) };
        if (ImGui::InputInt2("默认分辨率", Res))
        {
            ExportConfig.Width = static_cast<uint32>(std::max(320, Res[0]));
            ExportConfig.Height = static_cast<uint32>(std::max(240, Res[1]));
        }
        ImGui::Checkbox("打包离线预编译 SPIR-V Shader", &ExportConfig.bIncludePrecompiledShaders);
        ImGui::EndDisabled();

        ImGui::Separator();
        if (bBusy || ExportProgress.bFinished.load())
        {
            ImGui::ProgressBar(ExportProgress.Fraction.load(), ImVec2(460.0f, 0.0f));
            ImGui::TextWrapped("%s", ExportProgress.GetStage().c_str());
        }

        ImGui::Spacing();
        if (!bBusy)
        {
            if (ImGui::Button("开始导出", ImVec2(120.0f, 0.0f)))
            {
                ExportConfig.GameName = ExportGameNameBuf;
                ExportConfig.OutputDir = ExportOutputDirBuf;
                ExportConfig.IconPath = ExportIconPathBuf;
                if (ActiveWorld && !ActiveWorld->SceneFilePath.empty())
                {
                    ExportConfig.ScenePath = ActiveWorld->SceneFilePath;
                }
                ExportProgress.Reset();
                const FGameExportConfig CfgCopy = ExportConfig;
                FTaskGraph::Get().DispatchTask([this, CfgCopy]() {
                    FGameExporterRegistry::Get().Export(CfgCopy, &ExportProgress);
                });
            }
            ImGui::SameLine();
            if (ImGui::Button("关闭", ImVec2(100.0f, 0.0f)))
            {
                bShowExportModal = false;
                ImGui::CloseCurrentPopup();
            }
        }
        else
        {
            if (ImGui::Button("取消导出", ImVec2(120.0f, 0.0f)))
            {
                ExportProgress.bCancelRequested.store(true);
            }
        }
        ImGui::EndPopup();
    }

    ImGui::Render();
}

void UEditorEngine::TickAndRenderFrame(float DeltaSec, float TimeSec, uint64 FrameIndex)
{
    FThreadTimelineProfiler::Get().BeginFrame(FrameIndex);
    FScopedThreadTimelineSpan GTFrameSpan(FrameIndex, EThreadLane::GameThread, ESpanCategory::InputLogic, "GameThread Frame", 0);

    FSceneView SceneView;
    bool bImporting = false;
    {
        UNICORN_TIMELINE_SCOPE(FrameIndex, EThreadLane::GameThread, ESpanCategory::InputLogic, "输入与逻辑更新");
        PollPIEProcess();
        PollAsyncSceneImport();
        if (!ActiveWorld && !ActiveImportTask) return;

        bImporting = (ActiveImportTask != nullptr);

        // Debounce offscreen ViewportRT resize while dragging splitters (left mouse button held),
        // but apply fixed resolution preset switches immediately.
        const bool bLeftMouseDown = (SDL_GetMouseState(nullptr, nullptr) & SDL_BUTTON(SDL_BUTTON_LEFT)) != 0;
        if (!bImporting &&
            (PendingViewportSize.X != ViewportRTSize.X || PendingViewportSize.Y != ViewportRTSize.Y) &&
            (bRenderResPresetDirty || !bLeftMouseDown || FrameIndex <= 2))
        {
            bRenderResPresetDirty = false;
            RecreateViewportRT(static_cast<uint32>(PendingViewportSize.X), static_cast<uint32>(PendingViewportSize.Y));
        }

        if (!bImporting && ActiveWorld)
        {
            if (InitParams.bCameraSweep)
            {
                ActiveWorld->Camera.Position.X = ActiveWorld->DefaultCamera.Position.X + std::sin(TimeSec * 1.6f) * 140.0f;
                ActiveWorld->Camera.Position.Y = ActiveWorld->DefaultCamera.Position.Y + std::sin(TimeSec * 0.9f) * 260.0f;
                ActiveWorld->Camera.YawDeg = ActiveWorld->DefaultCamera.YawDeg + std::sin(TimeSec * 1.3f) * 28.0f;
                ActiveWorld->Camera.PitchDeg = ActiveWorld->DefaultCamera.PitchDeg + std::sin(TimeSec * 1.1f) * 10.0f;
            }
            UpdateCameraInput(*ActiveWorld, DeltaSec, bLookingWithMouse);
            ActiveWorld->SyncCameraToNode();
            ActiveWorld->Tick(DeltaSec, TimeSec);
            const FString ActiveTAA = Pipeline.GetGraphAsset().GetStageImpl("TemporalAA", "TAAPass");
            const bool bEnableJitter = (ActiveTAA == "TAAPass" || ActiveTAA == "TSRPass" || ActiveTAA == "DLSSPass" || ActiveTAA == "DLRRDenoiserPass");
            SceneView = ActiveWorld->BuildSceneView(ViewportRTSize, TimeSec, bEnableJitter);
            CachedSceneStats = ActiveWorld->Scene.ComputeGeometryStats(&SceneView);
            const FGPUCullStats GpuCull = Pipeline.GetGPUCullStats();
            if (GpuCull.bValid && GpuCull.TotalClusters > 0)
            {
                CachedSceneStats.bHasGpuCullStats = true;
                CachedSceneStats.TotalClusters = GpuCull.TotalClusters;
                CachedSceneStats.VisibleClusters = std::min(GpuCull.VisibleClusters, GpuCull.TotalClusters);
                CachedSceneStats.CulledClusters = CachedSceneStats.TotalClusters - CachedSceneStats.VisibleClusters;
                CachedSceneStats.TotalMeshlets = CachedSceneStats.TotalClusters;
                CachedSceneStats.VisibleMeshlets = CachedSceneStats.VisibleClusters;
                CachedSceneStats.VisibleTriangles =
                    (CachedSceneStats.TotalTriangles * static_cast<uint64>(CachedSceneStats.VisibleClusters)) /
                    static_cast<uint64>(CachedSceneStats.TotalClusters);
            }
        }
    }

    {
        UNICORN_TIMELINE_SCOPE(FrameIndex, EThreadLane::GameThread, ESpanCategory::EditorUI, "编辑器 UI");
        BuildEditorUI(DeltaSec, SceneView);
    }

    {
        UNICORN_TIMELINE_SCOPE(FrameIndex, EThreadLane::GameThread, ESpanCategory::SceneSync, "场景同步");
        if (!bImporting && ActiveWorld)
        {
            ActiveWorld->UpdateSceneGraphAndSyncScene(TimeSec, /*bAdvancePrevTransforms=*/false);
        }
    }
    auto DrawSnap = CloneDrawData(ImGui::GetDrawData());

    const FIntPoint SwapSize = VulkanRHI.GetViewport()->GetSize();
    if (bImporting)
    {
        {
            UNICORN_TIMELINE_SCOPE(FrameIndex, EThreadLane::GameThread, ESpanCategory::CommandRecordReplay, "入队渲染命令");
            ENQUEUE_RENDER_COMMAND(RenderEditorImportFrame)(
                [this, SwapSize, DrawSnap, FrameIndex](FRHICommandListImmediate& RHICmdList)
            {
                FScopedThreadTimelineSpan RTFrameSpan(FrameIndex, EThreadLane::RenderThread, ESpanCategory::CommandRecordReplay, "RenderThread Frame", 0);
                auto BackBuffer = VulkanRHI.GetViewport()->GetCurrentBackBuffer();
                const uint32 PoolSlot = static_cast<uint32>(FrameIndex % GMaxFramesInFlight);
                FRDGBuilder Builder(&TransientPools[PoolSlot], /*bEnableTimestamps=*/true, &TransientBufferPools[PoolSlot]);

                FRDGTextureHandle BackBufferHandle = Builder.RegisterExternalTexture("BackBuffer", BackBuffer, ERHIAccess::Unknown);
                Builder.QueueTextureExtraction(BackBufferHandle, ERHIAccess::Present);

                {
                    FRDGBuilder::FRDGStageScope StageScope(Builder, "EditorUI");
                    if (bDeveloperMode && PassSnapshotHook && PassSnapshotHook->HasPendingInspectOrReadback())
                    {
                        Builder.AddPass("EditorDevToolsInspectUpdate",
                            {},
                            {},
                            [this, FrameIndex](FRDGPassExecuteContext& Ctx)
                        {
                            if (PassSnapshotHook)
                            {
                                PassSnapshotHook->RecordInspectAndReadbackOnRenderThread(Ctx.RHICmdList, FrameIndex);
                            }
                        }, /*bNeverCull=*/true);
                    }
                    Builder.AddPass("EditorImGuiComposite",
                    {},
                    { { BackBufferHandle, ERHIAccess::RTV } },
                    [SwapSize, BackBufferHandle, DrawSnap](FRDGPassExecuteContext& Ctx)
                {
                    FRHIRenderingInfo Info;
                    Info.RenderArea = SwapSize;
                    Info.ColorAttachments = {
                        { Ctx.GetTexture(BackBufferHandle), ELoadOp::Clear, EStoreOp::Store, FLinearColor(0.04f, 0.045f, 0.06f, 1.0f) }
                    };
                    Ctx.RHICmdList.BeginRendering(Info);
                    if (DrawSnap)
                    {
                        Ctx.RHICmdList.ExecuteCustomNative([DrawSnap](void* NativeCmd)
                        {
                            ImGui_ImplVulkan_RenderDrawData(&DrawSnap->DrawData, static_cast<VkCommandBuffer>(NativeCmd));
                        });
                    }
                    Ctx.RHICmdList.EndRendering();
                });
                }

                Builder.Compile();
                RHICmdList.BeginFrame(FrameIndex);
                Builder.Execute(RHICmdList);
                LastCulledPasses = Builder.GetCulledPassCount();
                LastExecutedPasses = Builder.GetExecutedPassCount();
                LastAliasedSavedBytes = Builder.GetAliasedSavedBytes();

                VulkanRHI.SubmitCommandPacket(RHICmdList.ExtractPacket(), /*bPresent=*/true);
            });
        }
        GTFrameSpan.Finish();
        {
            UNICORN_TIMELINE_SCOPE(FrameIndex, EThreadLane::GameThread, ESpanCategory::SyncWait, "FrameEndSync 等待");
            FrameEndSync.Sync();
        }
        return;
    }

    FScene FrameScene;
    TMap<FString, FString> FrameStageImpls;
    ERenderPipelineMode FramePipelineMode = ERenderPipelineMode::Rasterization;
    {
        UNICORN_TIMELINE_SCOPE(FrameIndex, EThreadLane::GameThread, ESpanCategory::SceneSync, "快照场景");
        FrameScene = ActiveWorld->Scene.CaptureRenderSnapshot(ActiveWorld->bEnablePointLights);
        FrameScene.SceneBounds = ActiveWorld->SceneBounds;
        FrameStageImpls = Pipeline.GetGraphAsset().SnapshotStageImpls();
        FramePipelineMode = Pipeline.GetGraphAsset().GetPipelineMode();
    }
    const FRHITextureRef FrameViewportRT = ViewportRT;
    const ERHIAccess PrevVPAccess = bViewportRTInitialized ? ERHIAccess::SRVGraphics : ERHIAccess::Unknown;
    bViewportRTInitialized = true;
    const FPinInspectSelection FrameInspect = InspectSelection;

    const bool bDoFreezeCapture = bDeveloperMode && bPendingFreezeCapture;
    const bool bCaptureTimestamps = (bDeveloperMode && !ProfilerPanel.IsPaused()) || bDoFreezeCapture;
    const bool bAttachSnapshotHook = bDeveloperMode && !ProfilerPanel.IsTimingAndVramOnly() && (!ProfilerPanel.IsPaused() || bDoFreezeCapture);
    const TArray<FString> FrameExpandedKeys = bDoFreezeCapture ? TArray<FString>{} : CachedExpandedPassKeys;
    if (bAttachSnapshotHook && !PassSnapshotHook)
    {
        PassSnapshotHook = std::make_unique<FEditorPassSnapshotHook>(VulkanRHI, Pipeline.GetPinInspectPass());
    }
    if (bAttachSnapshotHook && PassSnapshotHook)
    {
        PassSnapshotHook->ConfigureForFrame(bDoFreezeCapture, FrameExpandedKeys, CachedRequestedBuffers, SceneView.NearZ, Pipeline.ToneMapPass.Exposure);
    }

    {
        UNICORN_TIMELINE_SCOPE(FrameIndex, EThreadLane::GameThread, ESpanCategory::CommandRecordReplay, "入队渲染命令");
        ENQUEUE_RENDER_COMMAND(RenderEditorFrame)(
            [this, FrameScene = std::move(FrameScene), FrameStageImpls = std::move(FrameStageImpls), FramePipelineMode, SceneView, SwapSize,
             FrameViewportRT, PrevVPAccess, FrameInspect, DrawSnap, FrameIndex, bCaptureTimestamps, bAttachSnapshotHook](FRHICommandListImmediate& RHICmdList)
        {
            FScopedThreadTimelineSpan RTFrameSpan(FrameIndex, EThreadLane::RenderThread, ESpanCategory::CommandRecordReplay, "RenderThread Frame", 0);
            auto BackBuffer = VulkanRHI.GetViewport()->GetCurrentBackBuffer();
            const uint32 PoolSlot = static_cast<uint32>(FrameIndex % GMaxFramesInFlight);
            FRDGBuilder Builder(&TransientPools[PoolSlot], bCaptureTimestamps, &TransientBufferPools[PoolSlot]);
            if (bAttachSnapshotHook && PassSnapshotHook)
            {
                Builder.SetPassSnapshotHook(PassSnapshotHook.get());
            }

            FRDGTextureHandle VPHandle = Builder.RegisterExternalTexture("Editor_ViewportRT", FrameViewportRT, PrevVPAccess);
            Builder.QueueTextureExtraction(VPHandle, ERHIAccess::SRVGraphics);

            FRDGTextureHandle BackBufferHandle = Builder.RegisterExternalTexture("BackBuffer", BackBuffer, ERHIAccess::Unknown);
            Builder.QueueTextureExtraction(BackBufferHandle, ERHIAccess::Present);

            {
                UNICORN_TIMELINE_SCOPE(FrameIndex, EThreadLane::RenderThread, ESpanCategory::RDGBuildCompile, "RDG 构建");
                Pipeline.BuildFrame(Builder, FrameScene, GPUScene, SceneView, VPHandle, FrameInspect.Mode, FrameInspect.PinName, FrameIndex, &FrameStageImpls, FramePipelineMode, /*bUseAssetMode=*/false);

                {
                    FRDGBuilder::FRDGStageScope StageScope(Builder, "EditorUI");
                    if (bDeveloperMode && PassSnapshotHook && PassSnapshotHook->HasPendingInspectOrReadback())
                    {
                        Builder.AddPass("EditorDevToolsInspectUpdate",
                            {},
                            {},
                            [this, FrameIndex](FRDGPassExecuteContext& Ctx)
                        {
                            if (PassSnapshotHook)
                            {
                                PassSnapshotHook->RecordInspectAndReadbackOnRenderThread(Ctx.RHICmdList, FrameIndex);
                            }
                        }, /*bNeverCull=*/true);
                    }
                    Builder.AddPass("EditorImGuiComposite",
                    { { VPHandle, ERHIAccess::SRVGraphics } },
                    { { BackBufferHandle, ERHIAccess::RTV } },
                    [SwapSize, BackBufferHandle, DrawSnap](FRDGPassExecuteContext& Ctx)
                {
                    FRHIRenderingInfo Info;
                    Info.RenderArea = SwapSize;
                    Info.ColorAttachments = {
                        { Ctx.GetTexture(BackBufferHandle), ELoadOp::Clear, EStoreOp::Store, FLinearColor(0.01f, 0.012f, 0.018f, 1.0f) }
                    };
                    Ctx.RHICmdList.BeginRendering(Info);
                    if (DrawSnap)
                    {
                        Ctx.RHICmdList.ExecuteCustomNative([DrawSnap](void* NativeCmd)
                        {
                            ImGui_ImplVulkan_RenderDrawData(&DrawSnap->DrawData, static_cast<VkCommandBuffer>(NativeCmd));
                        });
                    }
                    Ctx.RHICmdList.EndRendering();
                });
                }

                if (bDumpEditorUI)
                {
                    if (!EditorCaptureRT ||
                        EditorCaptureRT->GetDesc().Width != static_cast<uint32>(SwapSize.X) ||
                        EditorCaptureRT->GetDesc().Height != static_cast<uint32>(SwapSize.Y))
                    {
                        FRHITextureDesc CD{};
                        CD.Width = static_cast<uint32>(std::max(64, SwapSize.X));
                        CD.Height = static_cast<uint32>(std::max(64, SwapSize.Y));
                        CD.Depth = 1;
                        CD.MipLevels = 1;
                        CD.Format = EPixelFormat::R8G8B8A8_SRGB;
                        CD.Usage = ETextureUsageFlags::RenderTarget | ETextureUsageFlags::Sampled | ETextureUsageFlags::TransferSrc;
                        CD.DebugName = "Editor_UICaptureRT";
                        EditorCaptureRT = VulkanRHI.CreateTexture2D(CD);
                        bEditorCaptureRTInitialized = false;
                    }
                    if (EditorCaptureRT)
                    {
                        const FRHITextureRef CapRT = EditorCaptureRT;
                        const ERHIAccess PrevCapAccess = bEditorCaptureRTInitialized ? ERHIAccess::SRVGraphics : ERHIAccess::Unknown;
                        bEditorCaptureRTInitialized = true;
                        FRDGTextureHandle CapHandle = Builder.RegisterExternalTexture("Editor_UICaptureRT", CapRT, PrevCapAccess);
                        Builder.QueueTextureExtraction(CapHandle, ERHIAccess::SRVGraphics);
                        Builder.AddPass("EditorImGuiCapture",
                            { { VPHandle, ERHIAccess::SRVGraphics } },
                            { { CapHandle, ERHIAccess::RTV } },
                            [SwapSize, CapHandle, DrawSnap](FRDGPassExecuteContext& Ctx)
                        {
                            FRHIRenderingInfo Info;
                            Info.RenderArea = SwapSize;
                            Info.ColorAttachments = {
                                { Ctx.GetTexture(CapHandle), ELoadOp::Clear, EStoreOp::Store, FLinearColor(0.01f, 0.012f, 0.018f, 1.0f) }
                            };
                            Ctx.RHICmdList.BeginRendering(Info);
                            if (DrawSnap)
                            {
                                Ctx.RHICmdList.ExecuteCustomNative([DrawSnap](void* NativeCmd)
                                {
                                    ImGui_ImplVulkan_RenderDrawData(&DrawSnap->DrawData, static_cast<VkCommandBuffer>(NativeCmd));
                                });
                            }
                            Ctx.RHICmdList.EndRendering();
                        });
                    }
                }
            }

            {
                FScopedThreadTimelineSpan CompileSpan(FrameIndex, EThreadLane::RenderThread, ESpanCategory::RDGBuildCompile, "RDG 编译", 1);
                Builder.Compile();
                Pipeline.SetLatestCompiledGraph(Builder.CaptureCompiledGraph(FrameIndex));
                FRDGStats RDGStats{};
                RDGStats.ActivePasses = Builder.GetExecutedPassCount();
                RDGStats.CulledPasses = Builder.GetCulledPassCount();
                RDGStats.AliasedSavedBytes = Builder.GetAliasedSavedBytes();
                CompileSpan.SetRDGStats(RDGStats);
            }

            {
                UNICORN_TIMELINE_SCOPE(FrameIndex, EThreadLane::RenderThread, ESpanCategory::CommandRecordReplay, "命令录制");
                RHICmdList.BeginFrame(FrameIndex);
                RHICmdList.SetRecordSubOpTrace(bCaptureTimestamps);
                const uint32 PoolSlot = static_cast<uint32>(FrameIndex % GMaxFramesInFlight);
                auto& Pool = TransientPools[PoolSlot];
                auto& BufPool = TransientBufferPools[PoolSlot];
                Pool.BeginFrame(FrameIndex);
                BufPool.BeginFrame(FrameIndex);
                Builder.Execute(RHICmdList);
                Pipeline.SetLatestExecutedReport(Builder.GetExecutedFrameReport());
                Pool.SweepExpired(120);
                BufPool.SweepExpired(120);
                LastCulledPasses = Builder.GetCulledPassCount();
                LastExecutedPasses = Builder.GetExecutedPassCount();
                LastAliasedSavedBytes = Builder.GetAliasedSavedBytes();
            }

            // Finish RT active CPU frame span BEFORE SubmitCommandPacket so RHI queue
            // backpressure wait is recorded separately as SyncWait instead of inflating RT time.
            RTFrameSpan.Finish();
            VulkanRHI.SubmitCommandPacket(RHICmdList.ExtractPacket(), /*bPresent=*/true);
        });
    }

    GTFrameSpan.Finish();
    {
        UNICORN_TIMELINE_SCOPE(FrameIndex, EThreadLane::GameThread, ESpanCategory::SyncWait, "FrameEndSync 等待");
        FrameEndSync.Sync();
    }

    if (bDoFreezeCapture)
    {
        FRenderThread::Get().Flush();
        VulkanRHI.FlushRHIThread();
        VulkanRHI.WaitIdle();
        VulkanRHI.HarvestCompletedTimestampsNow();

        FProfilerFrozenSnapshot Snap;
        Snap.FrameIndex = FrameIndex;
        Snap.ActivePasses = LastExecutedPasses;
        Snap.CulledPasses = LastCulledPasses;
        Snap.PeakTransientBytes = GetTransientPoolPeakBytes();
        Snap.AliasedSavedBytes = LastAliasedSavedBytes;
        Snap.GPUSceneBytes = GPUScene.GetGpuPersistentBytes();
        Snap.ValidationErrors = VulkanRHI.GetValidationErrorCount();
        Snap.RealGpuFrameMs = VulkanRHI.GetLastFrameGpuTotalMs();
        Snap.bHasMemStats = VulkanRHI.GetMemoryStats(Snap.MemStats);
        Snap.SceneStats = CachedSceneStats;
        Snap.StageStats = Pipeline.GatherStageStats(VulkanRHI, ViewportRTSize);
        FThreadTimelineProfiler::Get().CaptureRecentFrames(8, Snap.TimelineFrames, Snap.TimelineSummary);
        if (PassSnapshotHook)
        {
            Snap.BufferSnapshots = PassSnapshotHook->CopyAllBufferSnapshots();
        }
        ProfilerPanel.CommitFrozenSnapshot(std::move(Snap));
        bPendingFreezeCapture = false;
    }
}
