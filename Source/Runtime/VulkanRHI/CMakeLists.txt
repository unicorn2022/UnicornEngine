unicorn_add_module(VulkanRHI "${CMAKE_CURRENT_SOURCE_DIR}")

target_link_libraries(VulkanRHI
    PUBLIC  Unicorn::RHI
    PRIVATE Unicorn::VulkanSDK Unicorn::SDL2 Unicorn::SpirvCross
)
if(TARGET Unicorn::NvidiaDLSS)
    target_link_libraries(VulkanRHI PRIVATE Unicorn::NvidiaDLSS)
endif()
