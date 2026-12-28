@echo off
setlocal EnableDelayedExpansion

set "REPO_ROOT=%~dp0"
if "%VULKAN_SDK%"=="" (
    if exist "D:\VulkanSDK\1.4.370.0\Bin\VkLayer_khronos_validation.json" (
        set "VULKAN_SDK=D:\VulkanSDK\1.4.370.0"
    )
)
if not "%VULKAN_SDK%"=="" (
    set "VK_ADD_LAYER_PATH=%VULKAN_SDK%\Bin"
)
set "UNICORN_SYNC_VALIDATION=1"

python "%REPO_ROOT%tools\verify_regression.py" %*
exit /b %ERRORLEVEL%
