add_executable(UnicornGame Main.cpp UnicornGame.rc)

target_compile_definitions(UnicornGame PRIVATE WITH_EDITOR=0)

target_link_libraries(UnicornGame PRIVATE
    Unicorn::RenderCore
    Unicorn::VulkanRHI
    Unicorn::SDL2
)

unicorn_copy_runtime_dlls(UnicornGame)
