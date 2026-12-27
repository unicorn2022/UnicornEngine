unicorn_add_module(Renderer "${CMAKE_CURRENT_SOURCE_DIR}")

target_link_libraries(Renderer
    PUBLIC Unicorn::Core Unicorn::RenderCore Unicorn::AssetCore
)
