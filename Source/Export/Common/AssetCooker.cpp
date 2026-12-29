#include "AssetCooker.h"
#include "Misc/Paths.h"
#include <filesystem>
#include <fstream>
#include <sstream>

namespace fs = std::filesystem;

namespace
{
    uint32 CopyDirFiltered(const fs::path& Src, const fs::path& Dst, bool bSkipCache = true)
    {
        std::error_code Ec;
        if (!fs::exists(Src, Ec)) return 0;
        fs::create_directories(Dst, Ec);
        uint32 Copied = 0;
        for (fs::recursive_directory_iterator It(Src, Ec), End; It != End && !Ec; It.increment(Ec))
        {
            const fs::path Rel = fs::relative(It->path(), Src, Ec);
            if (Ec) break;
            if (bSkipCache)
            {
                bool bInCache = false;
                for (const auto& Part : Rel)
                {
                    const FString S = Part.string();
                    if (S == "Cache" || S == "cache" || S == ".git")
                    {
                        bInCache = true;
                        break;
                    }
                }
                if (bInCache)
                {
                    if (It->is_directory(Ec)) It.disable_recursion_pending();
                    continue;
                }
            }
            const fs::path Target = Dst / Rel;
            if (It->is_directory(Ec))
            {
                fs::create_directories(Target, Ec);
            }
            else if (It->is_regular_file(Ec))
            {
                fs::create_directories(Target.parent_path(), Ec);
                fs::copy_file(It->path(), Target, fs::copy_options::overwrite_existing, Ec);
                if (!Ec) ++Copied;
            }
        }
        return Copied;
    }

    fs::path ResolveSceneSourcePath(const FString& ScenePath)
    {
        std::error_code Ec;
        if (!ScenePath.empty())
        {
            const fs::path Direct(ScenePath);
            if (fs::exists(Direct, Ec)) return fs::absolute(Direct, Ec);
            const fs::path UnderRoot = fs::path(FPaths::ProjectDir()) / ScenePath;
            if (fs::exists(UnderRoot, Ec)) return fs::absolute(UnderRoot, Ec);
        }
        const fs::path DefaultLuoTianyi = fs::path(FPaths::ScenesDir()) / "LuoTianyiDate" / "LuoTianyiDate.uscene";
        if (fs::exists(DefaultLuoTianyi, Ec)) return DefaultLuoTianyi;
        const fs::path DefaultCornell = fs::path(FPaths::ScenesDir()) / "CornellBox" / "CornellBox.uscene";
        if (fs::exists(DefaultCornell, Ec)) return DefaultCornell;
        return fs::path(FPaths::ScenesDir()) / "Sponza" / "Sponza.uscene";
    }
}

bool FAssetCooker::WritePlatformRenderGraph(EExportPlatform Platform, const FString& GraphFilePath)
{
    std::error_code Ec;
    const fs::path P(GraphFilePath);
    fs::create_directories(P.parent_path(), Ec);

    // Non-Windows platforms automatically disable DLSS/DLRR and select portable GI + denoiser defaults.
    const char* GIImpl = (Platform == EExportPlatform::Windows) ? "ReSTIRGIPass" : "SSGIPass";
    const char* DenoiserImpl = "SVGFDenoiserPass";
    const char* TAAImpl = "TAAPass";

    std::ostringstream OS;
    OS << "{\n"
       << "  \"GraphVersion\": 1,\n"
       << "  \"Name\": \"Default\",\n"
       << "  \"Stages\": {\n"
       << "    \"SkeletalSkinning\":     { \"Impl\": \"SkeletalSkinningPass\",          \"Pos\": [40, 230] },\n"
       << "    \"Visibility\":           { \"Impl\": \"GPUDrivenVisibilityPass\",       \"Pos\": [290, 200] },\n"
       << "    \"DeferredDecal\":        { \"Impl\": \"DeferredDecalPass\",             \"Pos\": [560, 220] },\n"
       << "    \"Shadow\":               { \"Impl\": \"CascadedShadowPass\",            \"Pos\": [560, 60] },\n"
       << "    \"DeferredLighting\":     { \"Impl\": \"ClusteredDeferredLightingPass\", \"Pos\": [830, 130] },\n"
       << "    \"GlobalIllumination\":   { \"Impl\": \"" << GIImpl << "\",                  \"Pos\": [830, 340] },\n"
       << "    \"GIDenoiser\":           { \"Impl\": \"" << DenoiserImpl << "\",              \"Pos\": [1100, 340] },\n"
       << "    \"LightingComposite\":    { \"Impl\": \"LightingCompositePass\",         \"Pos\": [1370, 190] },\n"
       << "    \"SkyAndCloud\":          { \"Impl\": \"SkyAndCloudPass\",               \"Pos\": [1620, 140] },\n"
       << "    \"Translucency\":         { \"Impl\": \"TranslucencyPass\",              \"Pos\": [1620, 290] },\n"
       << "    \"ParticleAndBillboard\": { \"Impl\": \"ParticleAndBillboardPass\",      \"Pos\": [1620, 440] },\n"
       << "    \"TemporalAA\":           { \"Impl\": \"" << TAAImpl << "\",                       \"Pos\": [1880, 200] },\n"
       << "    \"PostProcess\":          { \"Impl\": \"ToneMappingPass\",               \"Pos\": [2140, 200] }\n"
       << "  }\n"
       << "}\n";

    std::ofstream Out(P, std::ios::binary | std::ios::trunc);
    if (!Out.is_open()) return false;
    const FString Data = OS.str();
    Out.write(Data.data(), Data.size());
    return Out.good();
}

FCookResult FAssetCooker::CookScenePackage(
    const FGameExportConfig& Config,
    const FString& PackageRootDir,
    FExportProgress* Progress)
{
    FCookResult Res;
    std::error_code Ec;
    const fs::path Root(PackageRootDir);
    const fs::path ContentDst = Root / "Content";
    fs::create_directories(ContentDst, Ec);

    // 1. Copy Content/Engine/ (Localization, Branding, Fonts, RenderGraphs)
    if (Progress) Progress->SetStage(0.20f, "正在烘焙引擎公共资源 (Content/Engine)...");
    const fs::path EngineSrc = fs::path(FPaths::ContentDir()) / "Engine";
    Res.CopiedFiles += CopyDirFiltered(EngineSrc, ContentDst / "Engine", true);

    // 2. Rewrite platform-compatible Default.ugraph
    const fs::path GraphPath = ContentDst / "Engine" / "RenderGraphs" / "Default.ugraph";
    if (!WritePlatformRenderGraph(Config.Platform, GraphPath.generic_string()))
    {
        Res.ErrorMessage = "无法写入平台渲染管线配置: " + GraphPath.generic_string();
        return Res;
    }

    // 3. Copy target .uscene directory (scene + referenced models/textures)
    if (Progress) Progress->SetStage(0.40f, "正在烘焙目标场景资产...");
    const fs::path SceneSrc = ResolveSceneSourcePath(Config.ScenePath);
    if (!fs::exists(SceneSrc, Ec))
    {
        Res.ErrorMessage = "找不到目标场景文件: " + SceneSrc.generic_string();
        return Res;
    }

    const fs::path SceneDirSrc = SceneSrc.parent_path();
    const FString SceneFolderName = SceneDirSrc.filename().string();
    const fs::path SceneDirDst = ContentDst / "Scenes" / SceneFolderName;
    Res.CopiedFiles += CopyDirFiltered(SceneDirSrc, SceneDirDst, /*bSkipCache=*/false);

    Res.PackagedSceneRelPath = "Content/Scenes/" + SceneFolderName + "/" + SceneSrc.filename().string();
    Res.bSuccess = true;
    return Res;
}
