add_executable(CoreTests CoreTests.cpp)
target_link_libraries(CoreTests PRIVATE Unicorn::Core)
add_test(NAME CoreTests COMMAND CoreTests)

add_executable(RDGTests RDGTests.cpp)
target_link_libraries(RDGTests PRIVATE Unicorn::RenderCore)
add_test(NAME RDGTests COMMAND RDGTests)
