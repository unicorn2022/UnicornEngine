unicorn_add_module(Networking "${CMAKE_CURRENT_SOURCE_DIR}")

target_link_libraries(Networking
    PUBLIC Unicorn::Core Unicorn::Gameplay
)
if(TARGET Unicorn::ENet)
    target_link_libraries(Networking PUBLIC Unicorn::ENet)
    target_compile_definitions(Networking PUBLIC UNICORN_HAS_ENET=1)
else()
    target_compile_definitions(Networking PUBLIC UNICORN_HAS_ENET=0)
endif()
