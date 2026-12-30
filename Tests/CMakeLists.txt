add_executable(CoreTests CoreTests.cpp)
target_link_libraries(CoreTests PRIVATE Unicorn::Core)
add_test(NAME CoreTests COMMAND CoreTests)

add_executable(RDGTests RDGTests.cpp)
target_link_libraries(RDGTests PRIVATE Unicorn::RenderCore)
add_test(NAME RDGTests COMMAND RDGTests)

add_executable(AssetTests AssetTests.cpp)
target_link_libraries(AssetTests PRIVATE Unicorn::AssetCore)
add_test(NAME AssetTests COMMAND AssetTests)

add_executable(EngineTests EngineTests.cpp)
target_link_libraries(EngineTests PRIVATE Unicorn::Engine Unicorn::Export Unicorn::WebGPURHI Unicorn::UI Unicorn::Audio)
unicorn_copy_runtime_dlls(EngineTests)
add_test(NAME EngineTests COMMAND EngineTests)

if(TARGET Unicorn::Gameplay AND TARGET Unicorn::Networking)
    add_executable(GameplayTests GameplayTests.cpp)
    target_link_libraries(GameplayTests PRIVATE Unicorn::Core Unicorn::Gameplay Unicorn::Networking)
    add_test(NAME GameplayTests COMMAND GameplayTests)
endif()
