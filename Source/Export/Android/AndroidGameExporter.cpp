#include "AndroidGameExporter.h"
#include "Misc/Paths.h"
#include "AssetCooker.h"
#include "GameManifest.h"
#include "ShaderCompiler.h"
#include <cstdlib>
#include <filesystem>
#include <fstream>

namespace fs = std::filesystem;

namespace
{
    bool WriteText(const fs::path& Path, const FString& Content)
    {
        std::error_code Ec;
        fs::create_directories(Path.parent_path(), Ec);
        std::ofstream Out(Path, std::ios::binary | std::ios::trunc);
        if (!Out.is_open()) return false;
        Out.write(Content.data(), Content.size());
        return Out.good();
    }

    FString SanitizePackageId(const FString& Name)
    {
        FString Out;
        for (char C : Name)
        {
            if (std::isalnum(static_cast<unsigned char>(C)))
                Out += static_cast<char>(std::tolower(static_cast<unsigned char>(C)));
        }
        return Out.empty() ? "unicorndemo" : Out;
    }
}

FExportResult FAndroidGameExporter::Export(const FGameExportConfig& Config, FExportProgress* Progress)
{
    FExportResult Res;
    std::error_code Ec;

    const FString SafeName = Config.GameName.empty() ? "UnicornDemo" : Config.GameName;
    const FString PkgSuffix = SanitizePackageId(SafeName);
    const fs::path OutRoot = fs::path(Config.OutputDir) / (SafeName + "_Android");
    const fs::path AssetsDir = OutRoot / "app" / "src" / "main" / "assets";
    fs::create_directories(AssetsDir, Ec);

    if (Progress) Progress->SetStage(0.10f, "正在生成 Android Gradle / NDK 工程模板...");

    WriteText(OutRoot / "settings.gradle",
        "rootProject.name = '" + SafeName + "'\ninclude ':app'\n");

    WriteText(OutRoot / "build.gradle",
        "buildscript {\n"
        "    repositories { google(); mavenCentral() }\n"
        "    dependencies { classpath 'com.android.tools.build:gradle:8.5.0' }\n"
        "}\n"
        "allprojects {\n"
        "    repositories { google(); mavenCentral() }\n"
        "}\n");

    WriteText(OutRoot / "app" / "build.gradle",
        "plugins { id 'com.android.application' }\n"
        "android {\n"
        "    namespace 'com.unicornengine." + PkgSuffix + "'\n"
        "    compileSdk 34\n"
        "    defaultConfig {\n"
        "        applicationId 'com.unicornengine." + PkgSuffix + "'\n"
        "        minSdk 26\n"
        "        targetSdk 34\n"
        "        versionCode 1\n"
        "        versionName '1.0'\n"
        "        ndk { abiFilters 'arm64-v8a' }\n"
        "        externalNativeBuild {\n"
        "            cmake {\n"
        "                arguments '-DUNICORN_ENABLE_DLSS=OFF', '-DUNICORN_ENABLE_VALIDATION=OFF'\n"
        "            }\n"
        "        }\n"
        "    }\n"
        "    externalNativeBuild {\n"
        "        cmake { path 'src/main/cpp/CMakeLists.txt'; version '3.25.1' }\n"
        "    }\n"
        "}\n");

    WriteText(OutRoot / "app" / "src" / "main" / "AndroidManifest.xml",
        "<?xml version=\"1.0\" encoding=\"utf-8\"?>\n"
        "<manifest xmlns:android=\"http://schemas.android.com/apk/res/android\">\n"
        "    <uses-feature android:name=\"android.hardware.vulkan.level\" android:version=\"1\" android:required=\"true\" />\n"
        "    <uses-feature android:name=\"android.hardware.vulkan.version\" android:version=\"0x403000\" android:required=\"true\" />\n"
        "    <application android:label=\"" + SafeName + "\" android:hasCode=\"true\">\n"
        "        <activity android:name=\".UnicornActivity\"\n"
        "                  android:screenOrientation=\"landscape\"\n"
        "                  android:exported=\"true\"\n"
        "                  android:configChanges=\"orientation|screenSize|keyboardHidden\">\n"
        "            <intent-filter>\n"
        "                <action android:name=\"android.intent.action.MAIN\" />\n"
        "                <category android:name=\"android.intent.category.LAUNCHER\" />\n"
        "            </intent-filter>\n"
        "        </activity>\n"
        "    </application>\n"
        "</manifest>\n");

    WriteText(OutRoot / "app" / "src" / "main" / "java" / "com" / "unicornengine" / PkgSuffix / "UnicornActivity.java",
        "package com.unicornengine." + PkgSuffix + ";\n"
        "import org.libsdl.app.SDLActivity;\n"
        "public class UnicornActivity extends SDLActivity {\n"
        "    @Override protected String[] getLibraries() { return new String[] { \"SDL2\", \"UnicornGame\" }; }\n"
        "}\n");

    WriteText(OutRoot / "app" / "src" / "main" / "cpp" / "CMakeLists.txt",
        "cmake_minimum_required(VERSION 3.25)\n"
        "project(" + SafeName + "_Android LANGUAGES CXX C)\n"
        "set(CMAKE_CXX_STANDARD 20)\n"
        "set(UNICORN_ENABLE_DLSS OFF CACHE BOOL \"\" FORCE)\n"
        "# Point UNICORN_ENGINE_ROOT to UnicornEngine source tree when building natively.\n"
        "message(STATUS \"Android Vulkan template generated for " + SafeName + " (DLSS/RayQuery disabled).\")\n");

    Res.CopiedFiles += 6;

    // Cook assets with mobile downgrade (DLSS=OFF, RayQuery=OFF, SVGF+TAA)
    const FCookResult Cook = FAssetCooker::CookScenePackage(Config, AssetsDir.generic_string(), Progress);
    if (!Cook.bSuccess)
    {
        Res.ErrorMessage = Cook.ErrorMessage;
        return Res;
    }
    Res.CopiedFiles += Cook.CopiedFiles;

    if (Config.bIncludePrecompiledShaders)
    {
        if (Progress) Progress->SetStage(0.75f, "正在打包离线 SPIR-V Shader (Android)...");
        Res.CopiedShaders = FShaderCompilerManager::Get().ExportCachedSpirvToDir(
            (AssetsDir / "Shaders" / "Compiled").generic_string());
    }

    FGameManifest Manifest;
    Manifest.GameName = SafeName;
    Manifest.DefaultScene = Cook.PackagedSceneRelPath;
    Manifest.WindowTitle = SafeName;
    Manifest.RenderGraph = "Content/Engine/RenderGraphs/Default.ugraph";
    Manifest.Platform = "android";
    Manifest.QualityPreset = ExportQualityToString(Config.QualityPreset);
    Manifest.Width = std::max(320u, Config.Width);
    Manifest.Height = std::max(240u, Config.Height);
    Manifest.bEnableDLSS = false;
    Manifest.bEnableRayQuery = false;
    Manifest.SaveToFile((AssetsDir / "GameManifest.json").generic_string());
    ++Res.CopiedFiles;

    const char* NdkEnv = std::getenv("ANDROID_NDK_HOME");
    const char* SdkEnv = std::getenv("ANDROID_SDK_ROOT");
    const FString ThirdPartyNdk = FPaths::ProjectDir() + "/ThirdParty/android_ndk-src";
    const FString ThirdPartyGradle = FPaths::ProjectDir() + "/ThirdParty/gradle_dist-src";
    const bool bHasNdk = (NdkEnv && NdkEnv[0] != '\0') || fs::exists(ThirdPartyNdk, Ec);
    const bool bHasSdk = (SdkEnv && SdkEnv[0] != '\0');
    const bool bHasGradle = fs::exists(OutRoot / "gradlew.bat", Ec) || fs::exists(OutRoot / "gradlew", Ec) || fs::exists(ThirdPartyGradle, Ec);
    bool bBuiltApk = false;
    if (Config.bRunPlatformToolchain && bHasNdk && bHasSdk && bHasGradle)
    {
        if (Progress) Progress->SetStage(0.90f, "检测到 Android NDK/SDK，正在执行 gradlew assembleRelease...");
        const FString Cmd = "cd /d \"" + OutRoot.string() + "\" && gradlew.bat assembleRelease";
        bBuiltApk = (std::system(Cmd.c_str()) == 0);
    }

    Res.bSuccess = true;
    Res.OutputPath = OutRoot.generic_string();
    Res.Summary = FString(bBuiltApk ? "Android APK 构建完成: " : "Android Gradle/NDK 工程模板已导出: ")
                + OutRoot.generic_string()
                + " (文件=" + std::to_string(Res.CopiedFiles)
                + ", 预编译Shader=" + std::to_string(Res.CopiedShaders) + ")";
    return Res;
}
