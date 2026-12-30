include_guard(GLOBAL)

include(FetchContent)
set(FETCHCONTENT_BASE_DIR "${CMAKE_SOURCE_DIR}/ThirdParty" CACHE PATH "Third-party source cache" FORCE)
set(FETCHCONTENT_UPDATES_DISCONNECTED ON CACHE BOOL "Skip updating already-fetched third-party sources")

function(unicorn_setup_third_party)
    # Reuse already-fetched source trees to stay offline and avoid subbuild generator clashes
    if(EXISTS "${CMAKE_SOURCE_DIR}/ThirdParty/meshoptimizer-src/CMakeLists.txt")
        set(FETCHCONTENT_SOURCE_DIR_MESHOPTIMIZER "${CMAKE_SOURCE_DIR}/ThirdParty/meshoptimizer-src" CACHE PATH "" FORCE)
    endif()
    if(EXISTS "${CMAKE_SOURCE_DIR}/ThirdParty/assimp-src/CMakeLists.txt")
        set(FETCHCONTENT_SOURCE_DIR_ASSIMP "${CMAKE_SOURCE_DIR}/ThirdParty/assimp-src" CACHE PATH "" FORCE)
    endif()
    if(EXISTS "${CMAKE_SOURCE_DIR}/ThirdParty/stb-src")
        set(FETCHCONTENT_SOURCE_DIR_STB "${CMAKE_SOURCE_DIR}/ThirdParty/stb-src" CACHE PATH "" FORCE)
    endif()
    if(EXISTS "${CMAKE_SOURCE_DIR}/ThirdParty/imgui-src/imgui.h")
        set(FETCHCONTENT_SOURCE_DIR_IMGUI "${CMAKE_SOURCE_DIR}/ThirdParty/imgui-src" CACHE PATH "" FORCE)
    endif()
    if(EXISTS "${CMAKE_SOURCE_DIR}/ThirdParty/nvidia_dlss-src/include/nvsdk_ngx_vk.h")
        set(FETCHCONTENT_SOURCE_DIR_NVIDIA_DLSS "${CMAKE_SOURCE_DIR}/ThirdParty/nvidia_dlss-src" CACHE PATH "" FORCE)
    endif()
    if(EXISTS "${CMAKE_SOURCE_DIR}/ThirdParty/wgpu_native-src/include/webgpu/webgpu.h")
        set(FETCHCONTENT_SOURCE_DIR_WGPU_NATIVE "${CMAKE_SOURCE_DIR}/ThirdParty/wgpu_native-src" CACHE PATH "" FORCE)
    endif()
    if(EXISTS "${CMAKE_SOURCE_DIR}/ThirdParty/emsdk-src/emsdk.py")
        set(FETCHCONTENT_SOURCE_DIR_EMSDK "${CMAKE_SOURCE_DIR}/ThirdParty/emsdk-src" CACHE PATH "" FORCE)
    endif()
    if(EXISTS "${CMAKE_SOURCE_DIR}/ThirdParty/miniaudio-src/miniaudio.h")
        set(FETCHCONTENT_SOURCE_DIR_MINIAUDIO "${CMAKE_SOURCE_DIR}/ThirdParty/miniaudio-src" CACHE PATH "" FORCE)
    endif()
    if(EXISTS "${CMAKE_SOURCE_DIR}/ThirdParty/enet-src/include/enet/enet.h")
        set(FETCHCONTENT_SOURCE_DIR_ENET "${CMAKE_SOURCE_DIR}/ThirdParty/enet-src" CACHE PATH "" FORCE)
    endif()

    # ------------------------------------------------------------------------
    # 1. meshoptimizer (Vertex cache, overdraw, auto LOD, Meshlet builder)
    # ------------------------------------------------------------------------
    FetchContent_Declare(
        meshoptimizer
        GIT_REPOSITORY https://github.com/zeux/meshoptimizer.git
        GIT_TAG        v0.21
        GIT_SHALLOW    TRUE
    )
    set(MESHOPT_BUILD_DEMO OFF CACHE BOOL "" FORCE)
    set(MESHOPT_BUILD_GLTFPACK OFF CACHE BOOL "" FORCE)
    set(MESHOPT_BUILD_SHARED_LIBS OFF CACHE BOOL "" FORCE)
    set(MESHOPT_INSTALL OFF CACHE BOOL "" FORCE)
    FetchContent_MakeAvailable(meshoptimizer)

    # ------------------------------------------------------------------------
    # 2. Assimp (OBJ / FBX / glTF / Collada importers only for fast build)
    # ------------------------------------------------------------------------
    FetchContent_Declare(
        assimp
        GIT_REPOSITORY https://github.com/assimp/assimp.git
        GIT_TAG        v5.4.3
        GIT_SHALLOW    TRUE
    )
    set(BUILD_SHARED_LIBS OFF CACHE BOOL "" FORCE)
    set(ASSIMP_BUILD_TESTS OFF CACHE BOOL "" FORCE)
    set(ASSIMP_BUILD_ASSIMP_TOOLS OFF CACHE BOOL "" FORCE)
    set(ASSIMP_BUILD_SAMPLES OFF CACHE BOOL "" FORCE)
    set(ASSIMP_INSTALL OFF CACHE BOOL "" FORCE)
    set(ASSIMP_NO_EXPORT ON CACHE BOOL "" FORCE)
    set(ASSIMP_INJECT_DEBUG_POSTFIX OFF CACHE BOOL "" FORCE)
    set(ASSIMP_BUILD_ZLIB ON CACHE BOOL "" FORCE)
    set(ASSIMP_WARNINGS_AS_ERRORS OFF CACHE BOOL "" FORCE)
    set(ASSIMP_BUILD_ALL_IMPORTERS_BY_DEFAULT OFF CACHE BOOL "" FORCE)
    set(ASSIMP_BUILD_OBJ_IMPORTER ON CACHE BOOL "" FORCE)
    set(ASSIMP_BUILD_FBX_IMPORTER ON CACHE BOOL "" FORCE)
    set(ASSIMP_BUILD_GLTF_IMPORTER ON CACHE BOOL "" FORCE)
    set(ASSIMP_BUILD_COLLADA_IMPORTER ON CACHE BOOL "" FORCE)
    FetchContent_MakeAvailable(assimp)

    # ------------------------------------------------------------------------
    # 3. stb (single-header image loader: stb_image.h)
    # ------------------------------------------------------------------------
    FetchContent_Declare(
        stb
        GIT_REPOSITORY https://github.com/nothings/stb.git
        GIT_TAG        master
        GIT_SHALLOW    TRUE
        SOURCE_SUBDIR  "__nonexistent__"
    )
    FetchContent_MakeAvailable(stb)
    if(NOT TARGET Unicorn::STB)
        add_library(Unicorn_STB INTERFACE)
        add_library(Unicorn::STB ALIAS Unicorn_STB)
        target_include_directories(Unicorn_STB INTERFACE "${stb_SOURCE_DIR}")
    endif()

    # ------------------------------------------------------------------------
    # 4. Dear ImGui (Docking branch, SDL2 + Vulkan 1.3 Dynamic Rendering + Volk)
    # ------------------------------------------------------------------------
    FetchContent_Declare(
        imgui
        GIT_REPOSITORY https://github.com/ocornut/imgui.git
        GIT_TAG        v1.91.5-docking
        GIT_SHALLOW    TRUE
        SOURCE_SUBDIR  "__nonexistent__"
    )
    FetchContent_MakeAvailable(imgui)
    if(NOT TARGET Unicorn::ImGui)
        add_library(Unicorn_ImGui STATIC
            "${imgui_SOURCE_DIR}/imgui.cpp"
            "${imgui_SOURCE_DIR}/imgui_draw.cpp"
            "${imgui_SOURCE_DIR}/imgui_tables.cpp"
            "${imgui_SOURCE_DIR}/imgui_widgets.cpp"
            "${imgui_SOURCE_DIR}/backends/imgui_impl_sdl2.cpp"
            "${imgui_SOURCE_DIR}/backends/imgui_impl_vulkan.cpp"
        )
        add_library(Unicorn::ImGui ALIAS Unicorn_ImGui)
        target_include_directories(Unicorn_ImGui PUBLIC
            "${imgui_SOURCE_DIR}"
            "${imgui_SOURCE_DIR}/backends"
        )
        target_compile_definitions(Unicorn_ImGui PUBLIC IMGUI_IMPL_VULKAN_USE_VOLK)
        target_link_libraries(Unicorn_ImGui PUBLIC Unicorn::VulkanSDK Unicorn::SDL2)
    endif()

    # ------------------------------------------------------------------------
    # 5. NVIDIA DLSS / NGX SDK (M22-1: DLSS-SR + DLSS-RR / DLRR)
    # ------------------------------------------------------------------------
    if(UNICORN_FETCH_DLSS AND NOT (WIN32 OR (UNIX AND NOT APPLE)))
        message(STATUS "[UnicornEngine] NVIDIA DLSS SDK 仅支持 Windows/Linux x86_64，当前平台跳过下载。")
    elseif(UNICORN_FETCH_DLSS)
        FetchContent_Declare(
            nvidia_dlss
            GIT_REPOSITORY https://github.com/NVIDIA/DLSS.git
            GIT_TAG        v310.5.3
            GIT_SHALLOW    TRUE
            SOURCE_SUBDIR  "__nonexistent__"
        )
        message(STATUS "[UnicornEngine] 正在准备 NVIDIA DLSS/NGX SDK (v310.5.3) 至 ThirdParty/nvidia_dlss-src ...")
        FetchContent_MakeAvailable(nvidia_dlss)
        set(UNICORN_NGX_SDK_DIR "${nvidia_dlss_SOURCE_DIR}" CACHE PATH "Path to NVIDIA NGX SDK" FORCE)
    endif()

    if(UNICORN_NGX_SDK_DIR AND EXISTS "${UNICORN_NGX_SDK_DIR}/include/nvsdk_ngx_vk.h")
        set(_NGX_LIB "")
        set(_NGX_DLLS "")
        if(WIN32)
            foreach(_CAND
                "${UNICORN_NGX_SDK_DIR}/lib/Windows_x86_64/x64/nvsdk_ngx_d.lib"
                "${UNICORN_NGX_SDK_DIR}/lib/Windows_x86_64/x64/nvsdk_ngx_s.lib")
                if(EXISTS "${_CAND}")
                    file(SIZE "${_CAND}" _NGX_LIB_SIZE)
                    if(_NGX_LIB_SIZE GREATER 4096)
                        set(_NGX_LIB "${_CAND}")
                        break()
                    else()
                        message(WARNING "[UnicornEngine] 检测到疑似 Git LFS 指针文件 (${_NGX_LIB_SIZE}B): ${_CAND}，跳过 DLSS 链接并自动降级。")
                    endif()
                endif()
            endforeach()
            foreach(_DLL
                "${UNICORN_NGX_SDK_DIR}/lib/Windows_x86_64/rel/nvngx_dlss.dll"
                "${UNICORN_NGX_SDK_DIR}/lib/Windows_x86_64/rel/nvngx_dlssd.dll")
                if(EXISTS "${_DLL}")
                    file(SIZE "${_DLL}" _NGX_DLL_SIZE)
                    if(_NGX_DLL_SIZE GREATER 4096)
                        list(APPEND _NGX_DLLS "${_DLL}")
                    else()
                        message(WARNING "[UnicornEngine] 检测到疑似 Git LFS 指针 DLL (${_NGX_DLL_SIZE}B): ${_DLL}，已跳过。")
                    endif()
                endif()
            endforeach()
        elseif(UNIX AND NOT APPLE)
            foreach(_CAND "${UNICORN_NGX_SDK_DIR}/lib/Linux_x86_64/libnvsdk_ngx.a")
                if(EXISTS "${_CAND}")
                    file(SIZE "${_CAND}" _NGX_LIB_SIZE)
                    if(_NGX_LIB_SIZE GREATER 4096)
                        set(_NGX_LIB "${_CAND}")
                        break()
                    else()
                        message(WARNING "[UnicornEngine] 检测到疑似 Git LFS 指针文件 (${_NGX_LIB_SIZE}B): ${_CAND}，跳过 DLSS 链接并自动降级。")
                    endif()
                endif()
            endforeach()
        endif()

        if(_NGX_LIB)
            if(NOT TARGET Unicorn::NvidiaDLSS)
                add_library(Unicorn_NvidiaDLSS INTERFACE)
                add_library(Unicorn::NvidiaDLSS ALIAS Unicorn_NvidiaDLSS)
                target_include_directories(Unicorn_NvidiaDLSS INTERFACE "${UNICORN_NGX_SDK_DIR}/include")
                target_link_libraries(Unicorn_NvidiaDLSS INTERFACE "${_NGX_LIB}")
            endif()
            set(UNICORN_ENABLE_DLSS ON CACHE BOOL "Enable NVIDIA DLSS-SR and DLSS-RR (DLRR)" FORCE)
            set(UNICORN_DLSS_RUNTIME_DLLS "${_NGX_DLLS}" CACHE INTERNAL "DLSS runtime DLLs to copy")
            message(STATUS "[UnicornEngine] NVIDIA DLSS/NGX SDK 已就绪: ${UNICORN_NGX_SDK_DIR} (Lib=${_NGX_LIB})")
        else()
            message(WARNING "[UnicornEngine] 已找到 NGX 头文件，但未找到适配当前平台的静态库: ${UNICORN_NGX_SDK_DIR}")
        endif()
    endif()

    # ------------------------------------------------------------------------
    # 6. gfx-rs wgpu-native (M22-3: Real Native WebGPURHI Backend)
    # ------------------------------------------------------------------------
    set(_UNICORN_WGPU_READY OFF)
    if(UNICORN_FETCH_WGPU AND (WIN32 OR (UNIX AND NOT APPLE)))
        if(WIN32)
            set(_WGPU_URL "https://github.com/gfx-rs/wgpu-native/releases/download/v27.0.4.1/wgpu-windows-x86_64-msvc-release.zip")
        else()
            set(_WGPU_URL "https://github.com/gfx-rs/wgpu-native/releases/download/v27.0.4.1/wgpu-linux-x86_64-release.zip")
        endif()
        FetchContent_Declare(
            wgpu_native
            URL "${_WGPU_URL}"
            DOWNLOAD_EXTRACT_TIMESTAMP TRUE
            SOURCE_SUBDIR "__nonexistent__"
        )
        FetchContent_MakeAvailable(wgpu_native)

        if(EXISTS "${wgpu_native_SOURCE_DIR}/include/webgpu/webgpu.h")
            if(WIN32 AND EXISTS "${wgpu_native_SOURCE_DIR}/lib/wgpu_native.dll.lib" AND EXISTS "${wgpu_native_SOURCE_DIR}/lib/wgpu_native.dll")
                if(NOT TARGET Unicorn::WebGPU)
                    add_library(Unicorn_WebGPU SHARED IMPORTED GLOBAL)
                    add_library(Unicorn::WebGPU ALIAS Unicorn_WebGPU)
                    set_target_properties(Unicorn_WebGPU PROPERTIES
                        IMPORTED_IMPLIB "${wgpu_native_SOURCE_DIR}/lib/wgpu_native.dll.lib"
                        IMPORTED_LOCATION "${wgpu_native_SOURCE_DIR}/lib/wgpu_native.dll"
                        INTERFACE_INCLUDE_DIRECTORIES "${wgpu_native_SOURCE_DIR}/include"
                    )
                endif()
                set(UNICORN_WGPU_RUNTIME_DLL "${wgpu_native_SOURCE_DIR}/lib/wgpu_native.dll" CACHE INTERNAL "wgpu_native runtime DLL")
                set(_UNICORN_WGPU_READY ON)
            elseif(UNIX AND NOT APPLE AND EXISTS "${wgpu_native_SOURCE_DIR}/lib/libwgpu_native.so")
                if(NOT TARGET Unicorn::WebGPU)
                    add_library(Unicorn_WebGPU SHARED IMPORTED GLOBAL)
                    add_library(Unicorn::WebGPU ALIAS Unicorn_WebGPU)
                    set_target_properties(Unicorn_WebGPU PROPERTIES
                        IMPORTED_LOCATION "${wgpu_native_SOURCE_DIR}/lib/libwgpu_native.so"
                        INTERFACE_INCLUDE_DIRECTORIES "${wgpu_native_SOURCE_DIR}/include"
                    )
                endif()
                set(_UNICORN_WGPU_READY ON)
            endif()
        endif()
    endif()
    set(UNICORN_HAS_WGPU_NATIVE "${_UNICORN_WGPU_READY}" CACHE INTERNAL "Whether wgpu-native SDK is available")
    if(_UNICORN_WGPU_READY)
        message(STATUS "[UnicornEngine] wgpu-native SDK 已就绪: ${wgpu_native_SOURCE_DIR}")
    endif()

    # ------------------------------------------------------------------------
    # 7. Optional Export SDKs: Emscripten (M22-4) & Android NDK/Gradle (M22-2)
    # ------------------------------------------------------------------------
    if(UNICORN_FETCH_EMSDK)
        FetchContent_Declare(
            emsdk
            GIT_REPOSITORY https://github.com/emscripten-core/emsdk.git
            GIT_TAG        3.1.74
            GIT_SHALLOW    TRUE
            SOURCE_SUBDIR  "__nonexistent__"
        )
        FetchContent_MakeAvailable(emsdk)
    endif()

    if(UNICORN_FETCH_ANDROID_NDK)
        if(WIN32)
            set(_NDK_URL "https://dl.google.com/android/repository/android-ndk-r27c-windows.zip")
        else()
            set(_NDK_URL "https://dl.google.com/android/repository/android-ndk-r27c-linux.zip")
        endif()
        FetchContent_Declare(android_ndk URL "${_NDK_URL}" DOWNLOAD_EXTRACT_TIMESTAMP TRUE SOURCE_SUBDIR "__nonexistent__")
        FetchContent_MakeAvailable(android_ndk)
        FetchContent_Declare(gradle_dist URL "https://services.gradle.org/distributions/gradle-8.11.1-bin.zip" DOWNLOAD_EXTRACT_TIMESTAMP TRUE SOURCE_SUBDIR "__nonexistent__")
        FetchContent_MakeAvailable(gradle_dist)
    endif()

    # ------------------------------------------------------------------------
    # 8. miniaudio (M29-4: single-header cross-platform 3D audio engine)
    # ------------------------------------------------------------------------
    FetchContent_Declare(
        miniaudio
        GIT_REPOSITORY https://github.com/mackron/miniaudio.git
        GIT_TAG        877ea4a7c2601c7b0f2a44e83dfac42e6470fea6
        GIT_SHALLOW    TRUE
        SOURCE_SUBDIR  "__nonexistent__"
    )
    FetchContent_MakeAvailable(miniaudio)
    if(NOT TARGET Unicorn::miniaudio AND EXISTS "${miniaudio_SOURCE_DIR}/miniaudio.h")
        add_library(Unicorn_miniaudio INTERFACE)
        add_library(Unicorn::miniaudio ALIAS Unicorn_miniaudio)
        target_include_directories(Unicorn_miniaudio INTERFACE "${miniaudio_SOURCE_DIR}")
    endif()

    # ------------------------------------------------------------------------
    # 9. ENet (M31-2: lightweight reliable UDP networking)
    # ------------------------------------------------------------------------
    FetchContent_Declare(
        enet
        GIT_REPOSITORY https://github.com/lsalzman/enet.git
        GIT_TAG        5aa1b688acc939f315307eb5e59df109638dbcdd
        GIT_SHALLOW    TRUE
        SOURCE_SUBDIR  "__nonexistent__"
    )
    FetchContent_MakeAvailable(enet)
    if(NOT TARGET Unicorn::ENet AND EXISTS "${enet_SOURCE_DIR}/include/enet/enet.h")
        add_library(Unicorn_ENet STATIC
            "${enet_SOURCE_DIR}/callbacks.c"
            "${enet_SOURCE_DIR}/compress.c"
            "${enet_SOURCE_DIR}/host.c"
            "${enet_SOURCE_DIR}/list.c"
            "${enet_SOURCE_DIR}/packet.c"
            "${enet_SOURCE_DIR}/peer.c"
            "${enet_SOURCE_DIR}/protocol.c"
            "${enet_SOURCE_DIR}/unix.c"
            "${enet_SOURCE_DIR}/win32.c"
        )
        add_library(Unicorn::ENet ALIAS Unicorn_ENet)
        target_include_directories(Unicorn_ENet PUBLIC "${enet_SOURCE_DIR}/include")
        if(WIN32)
            target_link_libraries(Unicorn_ENet PUBLIC ws2_32 winmm)
        endif()
    endif()
endfunction()
