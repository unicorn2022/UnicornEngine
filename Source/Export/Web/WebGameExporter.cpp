#include "WebGameExporter.h"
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
}

FExportResult FWebGameExporter::Export(const FGameExportConfig& Config, FExportProgress* Progress)
{
    FExportResult Res;
    std::error_code Ec;

    const FString SafeName = Config.GameName.empty() ? "UnicornDemo" : Config.GameName;
    const fs::path OutRoot = fs::path(Config.OutputDir) / (SafeName + "_Web");
    fs::create_directories(OutRoot, Ec);

    if (Progress) Progress->SetStage(0.15f, "正在生成 Web (WASM + WebGPU) 宿主页面与脚本...");

    const FCookResult Cook = FAssetCooker::CookScenePackage(Config, OutRoot.generic_string(), Progress);
    if (!Cook.bSuccess)
    {
        Res.ErrorMessage = Cook.ErrorMessage;
        return Res;
    }
    Res.CopiedFiles += Cook.CopiedFiles;

    if (Config.bIncludePrecompiledShaders)
    {
        if (Progress) Progress->SetStage(0.65f, "正在导出离线 Shader 清单 (SPIR-V -> WGSL 预处理输入)...");
        Res.CopiedShaders = FShaderCompilerManager::Get().ExportCachedSpirvToDir(
            (OutRoot / "Shaders" / "Compiled").generic_string());
    }

    FGameManifest Manifest;
    Manifest.GameName = SafeName;
    Manifest.DefaultScene = Cook.PackagedSceneRelPath;
    Manifest.WindowTitle = SafeName;
    Manifest.RenderGraph = "Content/Engine/RenderGraphs/Default.ugraph";
    Manifest.Platform = "web";
    Manifest.QualityPreset = ExportQualityToString(Config.QualityPreset);
    Manifest.Width = std::max(320u, Config.Width);
    Manifest.Height = std::max(240u, Config.Height);
    Manifest.bEnableDLSS = false;
    Manifest.bEnableRayQuery = false;
    Manifest.SaveToFile((OutRoot / "GameManifest.json").generic_string());
    ++Res.CopiedFiles;

    // index.html WebGPU host shell
    WriteText(OutRoot / "index.html",
        "<!doctype html>\n"
        "<html lang=\"zh-CN\">\n<head>\n<meta charset=\"utf-8\">\n"
        "<meta name=\"viewport\" content=\"width=device-width,initial-scale=1\">\n"
        "<title>" + SafeName + " - UnicornEngine WebGPU</title>\n"
        "<style>html,body{margin:0;height:100%;background:#111318;color:#e5e7eb;font-family:sans-serif;overflow:hidden}"
        "#status{position:fixed;top:12px;left:12px;padding:8px 12px;background:rgba(20,24,32,.8);border-radius:6px;font-size:13px}"
        "canvas{width:100vw;height:100vh;display:block}</style>\n</head>\n<body>\n"
        "<div id=\"status\">正在初始化 WebGPU (WASM W2)...</div>\n"
        "<canvas id=\"canvas\"></canvas>\n"
        "<script>\n"
        "(async () => {\n"
        "  const status = document.getElementById('status');\n"
        "  if (!navigator.gpu) {\n"
        "    status.textContent = '当前浏览器不支持 WebGPU，请使用新版 Chrome / Edge。';\n"
        "    return;\n"
        "  }\n"
        "  const adapter = await navigator.gpu.requestAdapter();\n"
        "  status.textContent = adapter ? 'WebGPU 就绪，等待加载 UnicornGame.wasm' : '未检测到可用 WebGPU 适配器';\n"
        "})();\n"
        "</script>\n"
        "</body>\n</html>\n");

    // Local preview HTTP server script
    WriteText(OutRoot / "serve_local.py",
        "#!/usr/bin/env python3\n"
        "import http.server, socketserver, pathlib, os\n"
        "os.chdir(pathlib.Path(__file__).resolve().parent)\n"
        "class H(http.server.SimpleHTTPRequestHandler):\n"
        "    extensions_map = {**http.server.SimpleHTTPRequestHandler.extensions_map, '.wasm': 'application/wasm', '.wgsl': 'text/wgsl'}\n"
        "with socketserver.TCPServer(('127.0.0.1', 8080), H) as httpd:\n"
        "    print('Serving UnicornEngine WebGPU at http://127.0.0.1:8080')\n"
        "    httpd.serve_forever()\n");

    // Emscripten W2 build scripts
    WriteText(OutRoot / "build_wasm.bat",
        "@echo off\n"
        "echo [UnicornEngine M18 Web W2] Building UnicornGame.wasm via Emscripten...\n"
        "where emcmake >nul 2>nul || (echo Please activate emsdk first. & exit /b 1)\n"
        "emcmake cmake -S %UNICORN_ENGINE_ROOT% -B build-web -DUNICORN_ENABLE_DLSS=OFF -DUNICORN_BUILD_TESTS=OFF\n"
        "cmake --build build-web --target UnicornGame --parallel\n");

    WriteText(OutRoot / "build_wasm.sh",
        "#!/usr/bin/env bash\nset -e\n"
        "emcmake cmake -S \"${UNICORN_ENGINE_ROOT}\" -B build-web -DUNICORN_ENABLE_DLSS=OFF -DUNICORN_BUILD_TESTS=OFF\n"
        "cmake --build build-web --target UnicornGame --parallel\n");

    Res.CopiedFiles += 4;

    Res.bSuccess = true;
    Res.OutputPath = OutRoot.generic_string();
    Res.Summary = "Web (WASM + WebGPU) 导出包已生成: " + OutRoot.generic_string()
                + " (文件=" + std::to_string(Res.CopiedFiles)
                + ", 预编译Shader=" + std::to_string(Res.CopiedShaders) + ")";
    return Res;
}
