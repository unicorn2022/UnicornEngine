include_guard(GLOBAL)

function(unicorn_setup_vulkan_sdk)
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
    set_target_properties(Unicorn_DXC PROPERTIES
        IMPORTED_IMPLIB "${UNICORN_VULKAN_SDK}/Lib/dxcompiler.lib"
        IMPORTED_LOCATION "${UNICORN_VULKAN_SDK}/Bin/dxcompiler.dll"
        INTERFACE_INCLUDE_DIRECTORIES "${UNICORN_VULKAN_SDK}/Include/dxc"
    )

    # SPIRV-Cross reflection target
    add_library(Unicorn_SpirvCross STATIC IMPORTED GLOBAL)
    add_library(Unicorn::SpirvCross ALIAS Unicorn_SpirvCross)
    set_target_properties(Unicorn_SpirvCross PROPERTIES
        IMPORTED_LOCATION "${UNICORN_VULKAN_SDK}/Lib/spirv-cross-reflect.lib"
        INTERFACE_INCLUDE_DIRECTORIES "${UNICORN_VULKAN_SDK}/Include"
        INTERFACE_LINK_LIBRARIES "${UNICORN_VULKAN_SDK}/Lib/spirv-cross-core.lib;${UNICORN_VULKAN_SDK}/Lib/spirv-cross-glsl.lib"
    )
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
    add_custom_command(TARGET ${TARGET_NAME} POST_BUILD
        COMMAND ${CMAKE_COMMAND} -E copy_if_different
            "${UNICORN_VULKAN_SDK}/Bin/SDL2.dll"
            "$<TARGET_FILE_DIR:${TARGET_NAME}>"
        COMMAND ${CMAKE_COMMAND} -E copy_if_different
            "${UNICORN_VULKAN_SDK}/Bin/dxcompiler.dll"
            "$<TARGET_FILE_DIR:${TARGET_NAME}>"
        COMMENT "正在拷贝 SDL2.dll 与 dxcompiler.dll 至输出目录..."
    )
endfunction()
