unicorn_add_module(AssetCore "${CMAKE_CURRENT_SOURCE_DIR}")

target_link_libraries(AssetCore
    PUBLIC  Unicorn::Core Unicorn::RenderCore
    PRIVATE assimp meshoptimizer Unicorn::STB
)
