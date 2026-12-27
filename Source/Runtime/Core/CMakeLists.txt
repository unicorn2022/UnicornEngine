unicorn_add_module(Core "${CMAKE_CURRENT_SOURCE_DIR}")

target_link_libraries(Core PUBLIC Unicorn::VulkanSDK)
