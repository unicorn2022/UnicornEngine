@echo off
setlocal
chcp 65001 >nul
title UnicornEngine Editor

cd /d "%~dp0"

set "EXE_PATH=%~dp0build-vs\bin\RelWithDebInfo\UnicornEditorApp.exe"
if exist "%EXE_PATH%" goto launch

set "EXE_PATH=%~dp0build\bin\UnicornEditorApp.exe"
if exist "%EXE_PATH%" goto launch

set "CMAKE_EXE=D:\Program\VS\Community\Common7\IDE\CommonExtensions\Microsoft\CMake\CMake\bin\cmake.exe"
if not exist "%CMAKE_EXE%" goto missing_cmake

echo [UnicornEngine Editor] 未找到可执行文件，正在自动配置并编译 UnicornEditorApp...
"%CMAKE_EXE%" --preset windows-vs2022
if errorlevel 1 goto build_fail

"%CMAKE_EXE%" --build --preset build-vs2022-editor
if errorlevel 1 goto build_fail

set "EXE_PATH=%~dp0build-vs\bin\RelWithDebInfo\UnicornEditorApp.exe"
if not exist "%EXE_PATH%" goto build_fail
goto launch

:missing_cmake
echo [UnicornEngine Editor] 错误: 未找到 CMake "%CMAKE_EXE%"，请先手动编译工程。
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
