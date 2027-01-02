add_executable(CoreTests CoreTests.cpp)
target_link_libraries(CoreTests PRIVATE Unicorn::Core)
add_test(NAME CoreTests COMMAND CoreTests WORKING_DIRECTORY "${CMAKE_SOURCE_DIR}")

add_executable(RDGTests RDGTests.cpp)
target_link_libraries(RDGTests PRIVATE Unicorn::RenderCore)
add_test(NAME RDGTests COMMAND RDGTests WORKING_DIRECTORY "${CMAKE_SOURCE_DIR}")

add_executable(AssetTests AssetTests.cpp)
target_link_libraries(AssetTests PRIVATE Unicorn::AssetCore)
add_test(NAME AssetTests COMMAND AssetTests WORKING_DIRECTORY "${CMAKE_SOURCE_DIR}")

add_executable(EngineTests EngineTests.cpp)
target_link_libraries(EngineTests PRIVATE Unicorn::Engine Unicorn::Export Unicorn::WebGPURHI Unicorn::UI Unicorn::Audio Unicorn::Networking)
unicorn_copy_runtime_dlls(EngineTests)
add_test(NAME EngineTests COMMAND EngineTests WORKING_DIRECTORY "${CMAKE_SOURCE_DIR}")
