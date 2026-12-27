unicorn_add_module(VulkanRHI "${CMAKE_CURRENT_SOURCE_DIR}")

target_link_libraries(VulkanRHI
    PUBLIC  Unicorn::RHI
    PRIVATE Unicorn::VulkanSDK Unicorn::SDL2
)
