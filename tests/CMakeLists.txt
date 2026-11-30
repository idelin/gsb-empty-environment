add_executable(cetverify_tests
    test_main.cpp
    elf_builder.cpp
)
target_link_libraries(cetverify_tests PRIVATE cetverify)
target_include_directories(cetverify_tests PRIVATE
    ${CMAKE_CURRENT_SOURCE_DIR}
    ${CMAKE_SOURCE_DIR}/include
)
target_compile_options(cetverify_tests PRIVATE
    -std=c++17 -Wall -Wextra -Wconversion -Werror
)
add_test(NAME cetverify_tests COMMAND cetverify_tests)
