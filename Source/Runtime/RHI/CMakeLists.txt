unicorn_add_module(RHI "${CMAKE_CURRENT_SOURCE_DIR}")

target_link_libraries(RHI PUBLIC Unicorn::Core)
