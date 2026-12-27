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
    )
    FetchContent_GetProperties(stb)
    if(NOT stb_POPULATED)
        FetchContent_Populate(stb)
    endif()
    if(NOT TARGET Unicorn::STB)
        add_library(Unicorn_STB INTERFACE)
        add_library(Unicorn::STB ALIAS Unicorn_STB)
        target_include_directories(Unicorn_STB INTERFACE "${stb_SOURCE_DIR}")
    endif()
endfunction()
