unicorn_add_module(Engine "${CMAKE_CURRENT_SOURCE_DIR}")

target_link_libraries(Engine
    PUBLIC Unicorn::Renderer Unicorn::VulkanRHI Unicorn::SDL2
)
if(WIN32)
    target_link_libraries(Engine PRIVATE mfplat mfreadwrite mfuuid ole32)
endif()
