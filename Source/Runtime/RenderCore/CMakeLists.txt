unicorn_add_module(RenderCore "${CMAKE_CURRENT_SOURCE_DIR}")

target_link_libraries(RenderCore
    PUBLIC  Unicorn::RHI
    PRIVATE Unicorn::DXC Unicorn::SpirvCross Unicorn::VulkanSDK
)
