unicorn_add_module(UI "${CMAKE_CURRENT_SOURCE_DIR}")

target_link_libraries(UI
    PUBLIC Unicorn::Engine Unicorn::ImGui
)
