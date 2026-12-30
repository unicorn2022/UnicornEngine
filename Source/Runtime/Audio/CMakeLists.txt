unicorn_add_module(Audio "${CMAKE_CURRENT_SOURCE_DIR}")

target_link_libraries(Audio
    PUBLIC Unicorn::Core
)
if(TARGET Unicorn::miniaudio)
    target_link_libraries(Audio PRIVATE Unicorn::miniaudio)
    target_compile_definitions(Audio PRIVATE UNICORN_HAS_MINIAUDIO=1)
else()
    target_compile_definitions(Audio PRIVATE UNICORN_HAS_MINIAUDIO=0)
endif()
if(UNIX AND NOT APPLE)
    target_link_libraries(Audio PRIVATE pthread m dl)
endif()
