# Headless dedicated authoritative game server (M31-3 / GAP-08)
# STRICT ZERO-GPU ISOLATION: Never link VulkanRHI, SDL2, Renderer, or ImGui!
add_executable(FourTiersServer Main.cpp)
target_link_libraries(FourTiersServer
    PRIVATE Unicorn::Core Unicorn::Gameplay Unicorn::Networking
)
