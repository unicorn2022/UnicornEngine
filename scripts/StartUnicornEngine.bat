@echo off
setlocal
chcp 65001 >nul
title UnicornEngine

for %%I in ("%~dp0..") do set "REPO_ROOT=%%~fI"
cd /d "%REPO_ROOT%"

set "EXE_PATH=%REPO_ROOT%\build-vs\bin\RelWithDebInfo\UnicornGame.exe"
if not exist "%EXE_PATH%" set "EXE_PATH=%REPO_ROOT%\build\bin\UnicornGame.exe"

if not exist "%EXE_PATH%" (
    echo [UnicornEngine] 未找到可执行文件: %EXE_PATH%
    set "VS_INSTALL_DIR="
    set "VSWHERE=%ProgramFiles(x86)%\Microsoft Visual Studio\Installer\vswhere.exe"
    if exist "%VSWHERE%" (
        for /f "usebackq delims=" %%i in (`"%VSWHERE%" -latest -products * -requires Microsoft.VisualStudio.Component.VC.Tools.x86.x64 -property installationPath`) do set "VS_INSTALL_DIR=%%i"
    )
    set "VCVARS="
    if defined VS_INSTALL_DIR if exist "%VS_INSTALL_DIR%\VC\Auxiliary\Build\vcvars64.bat" (
        set "VCVARS=%VS_INSTALL_DIR%\VC\Auxiliary\Build\vcvars64.bat"
    )
    set "CMAKE_EXE="
    if defined VS_INSTALL_DIR if exist "%VS_INSTALL_DIR%\Common7\IDE\CommonExtensions\Microsoft\CMake\CMake\bin\cmake.exe" (
        set "CMAKE_EXE=%VS_INSTALL_DIR%\Common7\IDE\CommonExtensions\Microsoft\CMake\CMake\bin\cmake.exe"
    )
    if not defined CMAKE_EXE (
        for /f "delims=" %%i in ('where cmake 2^>nul') do if not defined CMAKE_EXE set "CMAKE_EXE=%%i"
    )
    set "NINJA_EXE="
    if defined VS_INSTALL_DIR if exist "%VS_INSTALL_DIR%\Common7\IDE\CommonExtensions\Microsoft\CMake\Ninja\ninja.exe" (
        set "NINJA_EXE=%VS_INSTALL_DIR%\Common7\IDE\CommonExtensions\Microsoft\CMake\Ninja\ninja.exe"
    )
    if not defined NINJA_EXE (
        for /f "delims=" %%i in ('where ninja 2^>nul') do if not defined NINJA_EXE set "NINJA_EXE=%%i"
    )

    if not defined VCVARS (
        echo [UnicornEngine] 错误: 未找到 Visual Studio vcvars64.bat，请先手动编译工程。
        pause
        exit /b 1
    )
    if not defined CMAKE_EXE (
        echo [UnicornEngine] 错误: 未找到 CMake，请先安装 Visual Studio CMake 组件或将其加入 PATH。
        pause
        exit /b 1
    )
    echo [UnicornEngine] 正在自动配置并编译 UnicornGame...
    set "VC_DEFAULT_VER="
    if exist "%VS_INSTALL_DIR%\VC\Auxiliary\Build\Microsoft.VCToolsVersion.default.txt" (
        set /p VC_DEFAULT_VER=<"%VS_INSTALL_DIR%\VC\Auxiliary\Build\Microsoft.VCToolsVersion.default.txt"
    )
    if defined VC_DEFAULT_VER (
        call "%VCVARS%" -vcvars_ver=%VC_DEFAULT_VER% >nul
    ) else (
        call "%VCVARS%" >nul
    )
    set "VSLANG=1033"
    if defined NINJA_EXE (
        "%CMAKE_EXE%" -S "%REPO_ROOT%" -B "%REPO_ROOT%\build" -G Ninja -DCMAKE_BUILD_TYPE=RelWithDebInfo -DCMAKE_MSVC_DEBUG_INFORMATION_FORMAT=Embedded -DFETCHCONTENT_UPDATES_DISCONNECTED=ON -DCMAKE_MAKE_PROGRAM="%NINJA_EXE%"
    ) else (
        "%CMAKE_EXE%" -S "%REPO_ROOT%" -B "%REPO_ROOT%\build" -G Ninja -DCMAKE_BUILD_TYPE=RelWithDebInfo -DCMAKE_MSVC_DEBUG_INFORMATION_FORMAT=Embedded -DFETCHCONTENT_UPDATES_DISCONNECTED=ON
    )
    if errorlevel 1 (
        echo [UnicornEngine] CMake 配置失败。
        pause
        exit /b 1
    )
    "%CMAKE_EXE%" --build "%REPO_ROOT%\build" --target UnicornGame
    if errorlevel 1 (
        echo [UnicornEngine] 编译失败。
        pause
        exit /b 1
    )
)

echo [UnicornEngine] 正在启动引擎...
"%EXE_PATH%" %*
set "EXIT_CODE=%ERRORLEVEL%"

if not "%EXIT_CODE%"=="0" (
    echo [UnicornEngine] 引擎异常退出，退出码: %EXIT_CODE%
    pause
    exit /b %EXIT_CODE%
)

exit /b 0
