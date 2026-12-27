@echo off
setlocal
chcp 65001 >nul
title UnicornEngine

cd /d "%~dp0"

set "EXE_PATH=%~dp0build\bin\UnicornGame.exe"
set "VCVARS=D:\Program\VS\Community\VC\Auxiliary\Build\vcvars64.bat"
set "CMAKE_EXE=D:\Program\VS\Community\Common7\IDE\CommonExtensions\Microsoft\CMake\CMake\bin\cmake.exe"
set "NINJA_EXE=D:\Program\VS\Community\Common7\IDE\CommonExtensions\Microsoft\CMake\Ninja\ninja.exe"

if not exist "%EXE_PATH%" (
    echo [UnicornEngine] 未找到可执行文件: %EXE_PATH%
    if not exist "%VCVARS%" (
        echo [UnicornEngine] 错误: 未找到 Visual Studio 环境脚本 "%VCVARS%"，请先手动编译工程。
        pause
        exit /b 1
    )
    if not exist "%CMAKE_EXE%" (
        echo [UnicornEngine] 错误: 未找到 CMake "%CMAKE_EXE%"，请先手动编译工程。
        pause
        exit /b 1
    )
    echo [UnicornEngine] 正在自动配置并编译 UnicornGame...
    call "%VCVARS%" >nul
    set "VSLANG=1033"
    "%CMAKE_EXE%" -S "%~dp0" -B "%~dp0build" -G Ninja -DCMAKE_BUILD_TYPE=RelWithDebInfo -DCMAKE_MSVC_DEBUG_INFORMATION_FORMAT=Embedded -DFETCHCONTENT_UPDATES_DISCONNECTED=ON -DCMAKE_MAKE_PROGRAM="%NINJA_EXE%"
    if errorlevel 1 (
        echo [UnicornEngine] CMake 配置失败。
        pause
        exit /b 1
    )
    "%CMAKE_EXE%" --build "%~dp0build" --target UnicornGame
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
