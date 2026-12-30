cmake_minimum_required(VERSION 3.25)

if(POLICY CMP0141)
    cmake_policy(SET CMP0141 NEW)
    set(CMAKE_MSVC_DEBUG_INFORMATION_FORMAT "Embedded" CACHE STRING "" FORCE)
endif()

project(UnicornEngine
    VERSION 0.1.0
    DESCRIPTION "UnicornEngine - C++20 & Vulkan 1.3+ Rendering Engine"
    LANGUAGES CXX C
)

set(CMAKE_CXX_STANDARD 20)
set(CMAKE_CXX_STANDARD_REQUIRED ON)
set(CMAKE_CXX_EXTENSIONS OFF)

set(CMAKE_RUNTIME_OUTPUT_DIRECTORY "${CMAKE_BINARY_DIR}/bin")
set(CMAKE_LIBRARY_OUTPUT_DIRECTORY "${CMAKE_BINARY_DIR}/lib")
set(CMAKE_ARCHIVE_OUTPUT_DIRECTORY "${CMAKE_BINARY_DIR}/lib")

option(UNICORN_BUILD_TESTS "Build UnicornEngine unit tests" ON)
option(UNICORN_ENABLE_VALIDATION "Enable Vulkan validation layers" ON)
option(UNICORN_FETCH_DLSS "Auto-fetch NVIDIA DLSS/NGX SDK into ThirdParty/" OFF)
option(UNICORN_FETCH_WGPU "Auto-fetch gfx-rs wgpu-native SDK into ThirdParty/" ON)
option(UNICORN_FETCH_EMSDK "Auto-fetch Emscripten SDK into ThirdParty/ (for Web WASM export)" OFF)
option(UNICORN_FETCH_ANDROID_NDK "Auto-fetch Android NDK & Gradle into ThirdParty/ (for Android APK export)" OFF)
option(UNICORN_ENABLE_DLSS "Enable NVIDIA DLSS-SR and DLSS-RR (DLRR)" OFF)
set(UNICORN_NGX_SDK_DIR "" CACHE PATH "Path to NVIDIA NGX SDK (optional)")

if(MSVC)
    add_compile_options(/MP)
    add_compile_definitions(NOMINMAX WIN32_LEAN_AND_MEAN _CRT_SECURE_NO_WARNINGS)
endif()

list(APPEND CMAKE_MODULE_PATH "${CMAKE_SOURCE_DIR}/cmake")
include(UnicornBuildHelpers)

# Locate Vulkan SDK (bundled with Volk, VMA, GLM, SDL2, DXC, SPIRV-Cross)
unicorn_setup_vulkan_sdk()

# Third-party dependencies (Assimp, meshoptimizer, stb, ImGui, NVIDIA DLSS/NGX, wgpu-native)
if(EXISTS "${CMAKE_SOURCE_DIR}/cmake/ThirdParty.cmake")
    include(ThirdParty)
    unicorn_setup_third_party()
endif()

add_compile_definitions(
    UNICORN_ENABLE_VALIDATION=$<IF:$<BOOL:${UNICORN_ENABLE_VALIDATION}>,1,0>
    UNICORN_ENABLE_DLSS=$<IF:$<BOOL:${UNICORN_ENABLE_DLSS}>,1,0>
    UNICORN_HAS_WGPU_NATIVE=$<IF:$<BOOL:${UNICORN_HAS_WGPU_NATIVE}>,1,0>
)

# Strict UnicornEngine compiler flags (applied after third-party to avoid /utf-8 vs /source-charset:utf-8 conflict)
if(MSVC)
    add_compile_options(/utf-8 /W3 /permissive- /Zc:__cplusplus)
elseif(UNIX AND NOT APPLE)
    set(CMAKE_BUILD_RPATH "$ORIGIN")
    set(CMAKE_INSTALL_RPATH "$ORIGIN")
    add_compile_options(-Wall -Wextra -Wno-unused-parameter -Wno-missing-field-initializers -Wno-unknown-pragmas)
endif()

# Core runtime modules
add_subdirectory(Source/Runtime/Core)

if(EXISTS "${CMAKE_SOURCE_DIR}/Source/Runtime/RHI/CMakeLists.txt")
    add_subdirectory(Source/Runtime/RHI)
endif()
if(EXISTS "${CMAKE_SOURCE_DIR}/Source/Runtime/VulkanRHI/CMakeLists.txt")
    add_subdirectory(Source/Runtime/VulkanRHI)
endif()
if(EXISTS "${CMAKE_SOURCE_DIR}/Source/Runtime/WebGPURHI/CMakeLists.txt")
    add_subdirectory(Source/Runtime/WebGPURHI)
endif()
if(EXISTS "${CMAKE_SOURCE_DIR}/Source/Runtime/RenderCore/CMakeLists.txt")
    add_subdirectory(Source/Runtime/RenderCore)
endif()
if(EXISTS "${CMAKE_SOURCE_DIR}/Source/Runtime/AssetCore/CMakeLists.txt")
    add_subdirectory(Source/Runtime/AssetCore)
endif()
if(EXISTS "${CMAKE_SOURCE_DIR}/Source/Runtime/Renderer/CMakeLists.txt")
    add_subdirectory(Source/Runtime/Renderer)
endif()
if(EXISTS "${CMAKE_SOURCE_DIR}/Source/Runtime/Engine/CMakeLists.txt")
    add_subdirectory(Source/Runtime/Engine)
endif()
if(EXISTS "${CMAKE_SOURCE_DIR}/Source/Runtime/UI/CMakeLists.txt")
    add_subdirectory(Source/Runtime/UI)
endif()
if(EXISTS "${CMAKE_SOURCE_DIR}/Source/Runtime/Audio/CMakeLists.txt")
    add_subdirectory(Source/Runtime/Audio)
endif()
if(EXISTS "${CMAKE_SOURCE_DIR}/Source/Runtime/Networking/CMakeLists.txt")
    add_subdirectory(Source/Runtime/Networking)
endif()
if(EXISTS "${CMAKE_SOURCE_DIR}/Source/Export/CMakeLists.txt")
    add_subdirectory(Source/Export)
endif()
if(EXISTS "${CMAKE_SOURCE_DIR}/Source/Editor/UnicornEditor/CMakeLists.txt")
    add_subdirectory(Source/Editor/UnicornEditor)
endif()

# Programs
if(EXISTS "${CMAKE_SOURCE_DIR}/Source/Programs/UnicornEditorApp/CMakeLists.txt")
    add_subdirectory(Source/Programs/UnicornEditorApp)
    set_property(DIRECTORY ${CMAKE_CURRENT_SOURCE_DIR} PROPERTY VS_STARTUP_PROJECT UnicornEditorApp)
endif()
if(EXISTS "${CMAKE_SOURCE_DIR}/Source/Programs/UnicornGame/CMakeLists.txt")
    add_subdirectory(Source/Programs/UnicornGame)
endif()
if(TARGET UnicornEditorApp AND TARGET UnicornGame)
    add_dependencies(UnicornEditorApp UnicornGame)
endif()

# Optional interactive game submodule (Content/Games -> UnicornEngineGame.git)
if(UNICORN_BUILD_TESTS)
    enable_testing()
endif()
if(EXISTS "${CMAKE_SOURCE_DIR}/Content/Games/CMakeLists.txt")
    add_subdirectory(Content/Games)
endif()
if(TARGET UnicornEditorApp AND TARGET FourTiersGame)
    add_dependencies(UnicornEditorApp FourTiersGame)
endif()

# Tests
if(UNICORN_BUILD_TESTS AND EXISTS "${CMAKE_SOURCE_DIR}/Tests/CMakeLists.txt")
    enable_testing()
    add_subdirectory(Tests)
endif()
