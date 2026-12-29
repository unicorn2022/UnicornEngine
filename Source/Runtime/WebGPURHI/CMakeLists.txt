unicorn_add_module(WebGPURHI "${CMAKE_CURRENT_SOURCE_DIR}")

target_link_libraries(WebGPURHI PUBLIC Unicorn::RHI)
