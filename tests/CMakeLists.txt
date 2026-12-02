add_executable(clockpro_tests
    test_main.cpp
    test_core.cpp
    test_pin_dirty.cpp
    test_stress.cpp
    test_edge.cpp)
target_link_libraries(clockpro_tests PRIVATE clockpro)
target_compile_options(clockpro_tests PRIVATE -Wall -Wextra -Wpedantic)
add_test(NAME clockpro_tests COMMAND clockpro_tests)
