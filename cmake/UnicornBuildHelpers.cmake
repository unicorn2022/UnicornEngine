include_guard(GLOBAL)

function(unicorn_setup_vulkan_sdk)
    if(WIN32)
    if(UNICORN_VULKAN_SDK AND EXISTS "${UNICORN_VULKAN_SDK}/Include/vulkan/vulkan.h")
        file(TO_CMAKE_PATH "${UNICORN_VULKAN_SDK}" UNICORN_VULKAN_SDK)
    elseif(DEFINED ENV{VULKAN_SDK} AND EXISTS "$ENV{VULKAN_SDK}/Include/vulkan/vulkan.h")
        file(TO_CMAKE_PATH "$ENV{VULKAN_SDK}" UNICORN_VULKAN_SDK)
    else()
        set(_FOUND_VULKAN_SDK "")
        foreach(_ROOT "C:/VulkanSDK" "D:/VulkanSDK" "E:/VulkanSDK")
            if(EXISTS "${_ROOT}")
                file(GLOB _CANDIDATES LIST_DIRECTORIES true "${_ROOT}/*")
                list(SORT _CANDIDATES ORDER DESCENDING)
                foreach(_CAND ${_CANDIDATES})
                    if(IS_DIRECTORY "${_CAND}" AND EXISTS "${_CAND}/Include/vulkan/vulkan.h")
                        set(_FOUND_VULKAN_SDK "${_CAND}")
                        break()
                    endif()
                endforeach()
            endif()
            if(_FOUND_VULKAN_SDK)
                break()
            endif()
        endforeach()
        if(_FOUND_VULKAN_SDK)
            file(TO_CMAKE_PATH "${_FOUND_VULKAN_SDK}" UNICORN_VULKAN_SDK)
        elseif(EXISTS "D:/Program/Vulkan/Include/vulkan/vulkan.h")
            set(UNICORN_VULKAN_SDK "D:/Program/Vulkan")
        else()
            message(FATAL_ERROR "未找到 Vulkan SDK，请设置 VULKAN_SDK 环境变量或通过 -DUNICORN_VULKAN_SDK=<路径> 指定。")
        endif()
    endif()

    set(UNICORN_VULKAN_SDK "${UNICORN_VULKAN_SDK}" CACHE PATH "Path to Vulkan SDK" FORCE)
    set(UNICORN_VULKAN_SDK "${UNICORN_VULKAN_SDK}" PARENT_SCOPE)
    message(STATUS "[UnicornEngine] Vulkan SDK: ${UNICORN_VULKAN_SDK}")

    # Header-only + Vulkan/Volk/VMA/GLM interface target
    add_library(Unicorn_VulkanSDK INTERFACE)
    add_library(Unicorn::VulkanSDK ALIAS Unicorn_VulkanSDK)
    target_include_directories(Unicorn_VulkanSDK INTERFACE
        "${UNICORN_VULKAN_SDK}/Include"
        "${UNICORN_VULKAN_SDK}/Include/Volk"
        "${UNICORN_VULKAN_SDK}/Include/vma"
        "${UNICORN_VULKAN_SDK}/Include/glm"
    )
    target_compile_definitions(Unicorn_VulkanSDK INTERFACE
        VK_NO_PROTOTYPES
        VK_USE_PLATFORM_WIN32_KHR
        GLM_FORCE_RADIANS
        GLM_FORCE_DEPTH_ZERO_TO_ONE
        GLM_ENABLE_EXPERIMENTAL
    )

    # SDL2 target (bundled in Vulkan SDK)
    add_library(Unicorn_SDL2 SHARED IMPORTED GLOBAL)
    add_library(Unicorn::SDL2 ALIAS Unicorn_SDL2)
    set_target_properties(Unicorn_SDL2 PROPERTIES
        IMPORTED_IMPLIB "${UNICORN_VULKAN_SDK}/Lib/SDL2.lib"
        IMPORTED_LOCATION "${UNICORN_VULKAN_SDK}/Bin/SDL2.dll"
        INTERFACE_INCLUDE_DIRECTORIES "${UNICORN_VULKAN_SDK}/Include/SDL2"
        INTERFACE_COMPILE_DEFINITIONS "SDL_MAIN_HANDLED"
    )

    # DXC (DirectX Shader Compiler) target
    add_library(Unicorn_DXC SHARED IMPORTED GLOBAL)
    add_library(Unicorn::DXC ALIAS Unicorn_DXC)
    set(_UNICORN_DXC_INC "${UNICORN_VULKAN_SDK}/Include/dxc")
    set(_UNICORN_DXC_DEFS "UNICORN_VULKAN_SDK_DIR=\"${UNICORN_VULKAN_SDK}\"")
    if(EXISTS "${UNICORN_VULKAN_SDK}/Include/slang/slang.h")
        list(APPEND _UNICORN_DXC_INC "${UNICORN_VULKAN_SDK}/Include/slang")
        list(APPEND _UNICORN_DXC_DEFS "UNICORN_HAS_SLANG_HEADER=1")
    endif()
    set_target_properties(Unicorn_DXC PROPERTIES
        IMPORTED_IMPLIB "${UNICORN_VULKAN_SDK}/Lib/dxcompiler.lib"
        IMPORTED_LOCATION "${UNICORN_VULKAN_SDK}/Bin/dxcompiler.dll"
        INTERFACE_INCLUDE_DIRECTORIES "${_UNICORN_DXC_INC}"
        INTERFACE_COMPILE_DEFINITIONS "${_UNICORN_DXC_DEFS}"
    )

    # SPIRV-Cross reflection target
    add_library(Unicorn_SpirvCross STATIC IMPORTED GLOBAL)
    add_library(Unicorn::SpirvCross ALIAS Unicorn_SpirvCross)
    set_target_properties(Unicorn_SpirvCross PROPERTIES
        IMPORTED_LOCATION "${UNICORN_VULKAN_SDK}/Lib/spirv-cross-reflect.lib"
        INTERFACE_INCLUDE_DIRECTORIES "${UNICORN_VULKAN_SDK}/Include"
        INTERFACE_LINK_LIBRARIES "${UNICORN_VULKAN_SDK}/Lib/spirv-cross-core.lib;${UNICORN_VULKAN_SDK}/Lib/spirv-cross-glsl.lib"
    )
    else()
    # Linux / UNIX Vulkan SDK & system dependency discovery
    find_package(Threads REQUIRED)
    set(_VK_SEARCH_ROOTS "")
    if(UNICORN_VULKAN_SDK)
        list(APPEND _VK_SEARCH_ROOTS "${UNICORN_VULKAN_SDK}")
    endif()
    if(DEFINED ENV{VULKAN_SDK} AND NOT "$ENV{VULKAN_SDK}" STREQUAL "")
        list(APPEND _VK_SEARCH_ROOTS "$ENV{VULKAN_SDK}")
    endif()
    list(APPEND _VK_SEARCH_ROOTS "/usr" "/usr/local")

    find_path(UNICORN_VULKAN_INCLUDE_DIR
        NAMES vulkan/vulkan.h
        HINTS ${_VK_SEARCH_ROOTS}
        PATH_SUFFIXES include Include
    )
    if(NOT UNICORN_VULKAN_INCLUDE_DIR)
        message(FATAL_ERROR "未找到 vulkan/vulkan.h，请安装 libvulkan-dev 或设置 VULKAN_SDK 环境变量。")
    endif()

    find_path(UNICORN_VOLK_INCLUDE_DIR
        NAMES volk.h
        HINTS ${_VK_SEARCH_ROOTS} "${UNICORN_VULKAN_INCLUDE_DIR}"
        PATH_SUFFIXES volk Volk include/volk include/Volk include
    )
    find_path(UNICORN_VMA_INCLUDE_DIR
        NAMES vk_mem_alloc.h
        HINTS ${_VK_SEARCH_ROOTS} "${UNICORN_VULKAN_INCLUDE_DIR}"
        PATH_SUFFIXES vma include/vma include
    )
    find_path(UNICORN_GLM_INCLUDE_DIR
        NAMES glm/glm.hpp
        HINTS ${_VK_SEARCH_ROOTS} "${UNICORN_VULKAN_INCLUDE_DIR}"
        PATH_SUFFIXES include
    )

    set(_VK_INCLUDES "${UNICORN_VULKAN_INCLUDE_DIR}")
    foreach(_DIR "${UNICORN_VOLK_INCLUDE_DIR}" "${UNICORN_VMA_INCLUDE_DIR}" "${UNICORN_GLM_INCLUDE_DIR}")
        if(_DIR)
            list(APPEND _VK_INCLUDES "${_DIR}")
        endif()
    endforeach()
    list(REMOVE_DUPLICATES _VK_INCLUDES)

    add_library(Unicorn_VulkanSDK INTERFACE)
    add_library(Unicorn::VulkanSDK ALIAS Unicorn_VulkanSDK)
    target_include_directories(Unicorn_VulkanSDK INTERFACE ${_VK_INCLUDES})
    target_compile_definitions(Unicorn_VulkanSDK INTERFACE
        VK_NO_PROTOTYPES
        GLM_FORCE_RADIANS
        GLM_FORCE_DEPTH_ZERO_TO_ONE
        GLM_ENABLE_EXPERIMENTAL
    )
    target_link_libraries(Unicorn_VulkanSDK INTERFACE Threads::Threads ${CMAKE_DL_LIBS})

    # SDL2 target (system or SDK package)
    find_package(SDL2 REQUIRED)
    add_library(Unicorn_SDL2 INTERFACE)
    add_library(Unicorn::SDL2 ALIAS Unicorn_SDL2)
    target_compile_definitions(Unicorn_SDL2 INTERFACE "SDL_MAIN_HANDLED")
    if(TARGET SDL2::SDL2)
        target_link_libraries(Unicorn_SDL2 INTERFACE SDL2::SDL2)
    else()
        target_include_directories(Unicorn_SDL2 INTERFACE ${SDL2_INCLUDE_DIRS})
        target_link_libraries(Unicorn_SDL2 INTERFACE ${SDL2_LIBRARIES})
    endif()

    # DXC / Slang on Linux: probe headers for in-process dlopen API, with honest CLI fallback
    add_library(Unicorn_DXC INTERFACE)
    add_library(Unicorn::DXC ALIAS Unicorn_DXC)
    target_link_libraries(Unicorn_DXC INTERFACE ${CMAKE_DL_LIBS})
    find_path(UNICORN_DXC_INCLUDE_DIR
        NAMES dxcapi.h dxc/dxcapi.h
        HINTS ${_VK_SEARCH_ROOTS}
        PATH_SUFFIXES include include/dxc
    )
    if(UNICORN_DXC_INCLUDE_DIR)
        target_include_directories(Unicorn_DXC INTERFACE "${UNICORN_DXC_INCLUDE_DIR}")
        target_compile_definitions(Unicorn_DXC INTERFACE UNICORN_HAS_LIBDXC=1)
    endif()
    find_path(UNICORN_SLANG_INCLUDE_DIR
        NAMES slang.h slang/slang.h
        HINTS ${_VK_SEARCH_ROOTS}
        PATH_SUFFIXES include include/slang
    )
    if(UNICORN_SLANG_INCLUDE_DIR)
        target_include_directories(Unicorn_DXC INTERFACE "${UNICORN_SLANG_INCLUDE_DIR}")
        target_compile_definitions(Unicorn_DXC INTERFACE UNICORN_HAS_SLANG_HEADER=1)
    endif()

    # SPIRV-Cross reflection target
    find_path(UNICORN_SPIRV_CROSS_INCLUDE_DIR
        NAMES spirv_cross/spirv_reflect.hpp
        HINTS ${_VK_SEARCH_ROOTS}
        PATH_SUFFIXES include
    )
    find_library(UNICORN_SPIRV_CROSS_REFLECT_LIB NAMES spirv-cross-reflect HINTS ${_VK_SEARCH_ROOTS} PATH_SUFFIXES lib lib64)
    find_library(UNICORN_SPIRV_CROSS_CORE_LIB    NAMES spirv-cross-core    HINTS ${_VK_SEARCH_ROOTS} PATH_SUFFIXES lib lib64)
    find_library(UNICORN_SPIRV_CROSS_GLSL_LIB    NAMES spirv-cross-glsl    HINTS ${_VK_SEARCH_ROOTS} PATH_SUFFIXES lib lib64)
    if(NOT UNICORN_SPIRV_CROSS_INCLUDE_DIR OR NOT UNICORN_SPIRV_CROSS_REFLECT_LIB OR NOT UNICORN_SPIRV_CROSS_CORE_LIB OR NOT UNICORN_SPIRV_CROSS_GLSL_LIB)
        message(FATAL_ERROR "未找到 SPIRV-Cross 头文件或库，请安装 libspirv-cross-c-shared-dev / spirv-cross 或设置 VULKAN_SDK。")
    endif()
    add_library(Unicorn_SpirvCross INTERFACE)
    add_library(Unicorn::SpirvCross ALIAS Unicorn_SpirvCross)
    target_include_directories(Unicorn_SpirvCross INTERFACE "${UNICORN_SPIRV_CROSS_INCLUDE_DIR}")
    target_link_libraries(Unicorn_SpirvCross INTERFACE
        "${UNICORN_SPIRV_CROSS_REFLECT_LIB}"
        "${UNICORN_SPIRV_CROSS_CORE_LIB}"
        "${UNICORN_SPIRV_CROSS_GLSL_LIB}"
    )
    message(STATUS "[UnicornEngine] Linux Vulkan Include: ${UNICORN_VULKAN_INCLUDE_DIR}")
    endif()
endfunction()

# Automatically discover module sources in either flat Public/Private layout
# or layered SubModule/Cpp/{Public,Private} layout.
function(unicorn_add_module TARGET_NAME MODULE_DIR)
    set(MODULE_SOURCES "")
    set(MODULE_PUBLIC_INCLUDES "")
    set(MODULE_PRIVATE_INCLUDES "")

    # Flat layout: MODULE_DIR/Public & MODULE_DIR/Private
    if(EXISTS "${MODULE_DIR}/Public")
        list(APPEND MODULE_PUBLIC_INCLUDES "${MODULE_DIR}/Public")
        file(GLOB_RECURSE FLAT_PUB_HEADERS CONFIGURE_DEPENDS "${MODULE_DIR}/Public/*.h" "${MODULE_DIR}/Public/*.hpp")
        list(APPEND MODULE_SOURCES ${FLAT_PUB_HEADERS})
    endif()
    if(EXISTS "${MODULE_DIR}/Private")
        list(APPEND MODULE_PRIVATE_INCLUDES "${MODULE_DIR}/Private")
        file(GLOB_RECURSE FLAT_PRIV_SRCS CONFIGURE_DEPENDS "${MODULE_DIR}/Private/*.cpp" "${MODULE_DIR}/Private/*.c" "${MODULE_DIR}/Private/*.h")
        list(APPEND MODULE_SOURCES ${FLAT_PRIV_SRCS})
    endif()

    # Layered layout: MODULE_DIR/**/Cpp/Public & MODULE_DIR/**/Cpp/Private (arbitrary nesting depth)
    file(GLOB_RECURSE ALL_MODULE_FILES CONFIGURE_DEPENDS
        "${MODULE_DIR}/*.h"
        "${MODULE_DIR}/*.hpp"
        "${MODULE_DIR}/*.cpp"
        "${MODULE_DIR}/*.c"
    )
    foreach(SRC_FILE ${ALL_MODULE_FILES})
        file(TO_CMAKE_PATH "${SRC_FILE}" SRC_CMAKE_PATH)
        if("${SRC_CMAKE_PATH}" MATCHES "^(.*/Cpp/Public)/")
            list(APPEND MODULE_PUBLIC_INCLUDES "${CMAKE_MATCH_1}")
            if("${SRC_CMAKE_PATH}" MATCHES "\\.(h|hpp)$")
                list(APPEND MODULE_SOURCES "${SRC_FILE}")
            endif()
        elseif("${SRC_CMAKE_PATH}" MATCHES "^(.*/Cpp/Private)/")
            list(APPEND MODULE_PRIVATE_INCLUDES "${CMAKE_MATCH_1}")
            list(APPEND MODULE_SOURCES "${SRC_FILE}")
        endif()
    endforeach()

    if(MODULE_PUBLIC_INCLUDES)
        list(REMOVE_DUPLICATES MODULE_PUBLIC_INCLUDES)
    endif()
    if(MODULE_PRIVATE_INCLUDES)
        list(REMOVE_DUPLICATES MODULE_PRIVATE_INCLUDES)
    endif()
    list(REMOVE_DUPLICATES MODULE_SOURCES)
    add_library(${TARGET_NAME} STATIC ${MODULE_SOURCES})
    add_library(Unicorn::${TARGET_NAME} ALIAS ${TARGET_NAME})

    if(MODULE_PUBLIC_INCLUDES)
        target_include_directories(${TARGET_NAME} PUBLIC ${MODULE_PUBLIC_INCLUDES})
    endif()
    if(MODULE_PRIVATE_INCLUDES)
        target_include_directories(${TARGET_NAME} PRIVATE ${MODULE_PRIVATE_INCLUDES})
    endif()

    set_target_properties(${TARGET_NAME} PROPERTIES FOLDER "Runtime")
endfunction()

function(unicorn_copy_runtime_dlls TARGET_NAME)
    if(WIN32)
        add_custom_command(TARGET ${TARGET_NAME} POST_BUILD
            COMMAND ${CMAKE_COMMAND} -E copy_if_different
                "${UNICORN_VULKAN_SDK}/Bin/SDL2.dll"
                "$<TARGET_FILE_DIR:${TARGET_NAME}>"
            COMMAND ${CMAKE_COMMAND} -E copy_if_different
                "${UNICORN_VULKAN_SDK}/Bin/dxcompiler.dll"
                "$<TARGET_FILE_DIR:${TARGET_NAME}>"
            COMMENT "Copying SDL2.dll and dxcompiler.dll to output directory..."
        )
        if(UNICORN_DLSS_RUNTIME_DLLS)
            foreach(_DLL ${UNICORN_DLSS_RUNTIME_DLLS})
                if(EXISTS "${_DLL}")
                    add_custom_command(TARGET ${TARGET_NAME} POST_BUILD
                        COMMAND ${CMAKE_COMMAND} -E copy_if_different
                            "${_DLL}"
                            "$<TARGET_FILE_DIR:${TARGET_NAME}>"
                        COMMENT "Copying DLSS runtime DLL ${_DLL}..."
                    )
                endif()
            endforeach()
        endif()
        if(UNICORN_WGPU_RUNTIME_DLL AND EXISTS "${UNICORN_WGPU_RUNTIME_DLL}")
            add_custom_command(TARGET ${TARGET_NAME} POST_BUILD
                COMMAND ${CMAKE_COMMAND} -E copy_if_different
                    "${UNICORN_WGPU_RUNTIME_DLL}"
                    "$<TARGET_FILE_DIR:${TARGET_NAME}>"
                COMMENT "Copying wgpu_native.dll to output directory..."
            )
        endif()
    endif()
endfunction()
