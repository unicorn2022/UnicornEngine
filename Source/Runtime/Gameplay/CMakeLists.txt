unicorn_add_module(Gameplay "${CMAKE_CURRENT_SOURCE_DIR}")

target_link_libraries(Gameplay
    PUBLIC Unicorn::Core
)
