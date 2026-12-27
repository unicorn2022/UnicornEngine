@echo off
setlocal
chcp 65001 >nul
title UnicornEngine Editor

cd /d "%~dp0"

set "EXE_PATH=%~dp0build-vs\bin\RelWithDebInfo\UnicornEditorApp.exe"
if not exist "%EXE_PATH%" set "EXE_PATH=%~dp0build\bin\UnicornEditorApp.exe"

if not exist "%EXE_PATH%" (
    echo [UnicornEngine Editor] 未找到可执行文件，正在自动配置并编译 UnicornEditorApp...
    "D:\Program\VS\Community\Common7\IDE\CommonExtensions\Microsoft\CMake\CMake\bin\cmake.exe" --preset windows-vs2022
    if errorlevel 1 ( pause & exit /b 1 )
    "D:\Program\VS\Community\Common7\IDE\CommonExtensions\Microsoft\CMake\CMake\bin\cmake.exe" --build --preset build-vs2022-editor
    if errorlevel 1 ( pause & exit /b 1 )
    set "EXE_PATH=%~dp0build-vs\bin\RelWithDebInfo\UnicornEditorApp.exe"
)

echo [UnicornEngine Editor] 正在启动编辑器...
"%EXE_PATH%" %*
set "EXIT_CODE=%ERRORLEVEL%"
if not "%EXIT_CODE%"=="0" (
    echo [UnicornEngine Editor] 异常退出，退出码: %EXIT_CODE%
    pause
    exit /b %EXIT_CODE%
)
exit /b 0
