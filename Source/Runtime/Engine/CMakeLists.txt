unicorn_add_module(Engine "${CMAKE_CURRENT_SOURCE_DIR}")

target_link_libraries(Engine
    PUBLIC Unicorn::Renderer Unicorn::VulkanRHI Unicorn::SDL2
)
