add_executable(CoreTests CoreTests.cpp)
target_link_libraries(CoreTests PRIVATE Unicorn::Core)
add_test(NAME CoreTests COMMAND CoreTests)
