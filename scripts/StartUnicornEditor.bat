@echo off
setlocal
chcp 65001 >nul
title UnicornEngine Editor

for %%I in ("%~dp0..") do set "REPO_ROOT=%%~fI"
cd /d "%REPO_ROOT%"

set "EXE_PATH=%REPO_ROOT%\build-vs\bin\RelWithDebInfo\UnicornEditorApp.exe"
if exist "%EXE_PATH%" goto launch

set "EXE_PATH=%REPO_ROOT%\build\bin\UnicornEditorApp.exe"
if exist "%EXE_PATH%" goto launch

set "CMAKE_EXE="
set "VS_INSTALL_DIR="
set "VSWHERE=%ProgramFiles(x86)%\Microsoft Visual Studio\Installer\vswhere.exe"
if exist "%VSWHERE%" (
    for /f "usebackq delims=" %%i in (`"%VSWHERE%" -latest -products * -requires Microsoft.VisualStudio.Component.VC.Tools.x86.x64 -property installationPath`) do set "VS_INSTALL_DIR=%%i"
)
if defined VS_INSTALL_DIR if exist "%VS_INSTALL_DIR%\Common7\IDE\CommonExtensions\Microsoft\CMake\CMake\bin\cmake.exe" (
    set "CMAKE_EXE=%VS_INSTALL_DIR%\Common7\IDE\CommonExtensions\Microsoft\CMake\CMake\bin\cmake.exe"
)
if not defined CMAKE_EXE (
    for /f "delims=" %%i in ('where cmake 2^>nul') do if not defined CMAKE_EXE set "CMAKE_EXE=%%i"
)
if not defined CMAKE_EXE goto missing_cmake
if not exist "%CMAKE_EXE%" goto missing_cmake

echo [UnicornEngine Editor] 未找到可执行文件，正在自动配置并编译 UnicornEditorApp...
"%CMAKE_EXE%" --preset windows-vs2022
if errorlevel 1 goto build_fail

"%CMAKE_EXE%" --build --preset build-vs2022-editor
if errorlevel 1 goto build_fail

set "EXE_PATH=%REPO_ROOT%\build-vs\bin\RelWithDebInfo\UnicornEditorApp.exe"
if not exist "%EXE_PATH%" goto build_fail
goto launch

:missing_cmake
echo [UnicornEngine Editor] 错误: 未找到 CMake，请先安装 Visual Studio CMake 组件或将其加入 PATH。
pause
exit /b 1

:build_fail
echo [UnicornEngine Editor] 配置或编译失败。
pause
exit /b 1

:launch
echo [UnicornEngine Editor] 正在启动编辑器...
"%EXE_PATH%" %*
set "EXIT_CODE=%ERRORLEVEL%"
if not "%EXIT_CODE%"=="0" goto run_fail
exit /b 0

:run_fail
echo [UnicornEngine Editor] 异常退出，退出码: %EXIT_CODE%
pause
exit /b %EXIT_CODE%
