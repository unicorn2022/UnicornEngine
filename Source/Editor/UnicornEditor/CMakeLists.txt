unicorn_add_module(UnicornEditor "${CMAKE_CURRENT_SOURCE_DIR}")

target_compile_definitions(UnicornEditor PUBLIC WITH_EDITOR=1)

target_link_libraries(UnicornEditor
    PUBLIC Unicorn::Engine Unicorn::ImGui Unicorn::Export
)
