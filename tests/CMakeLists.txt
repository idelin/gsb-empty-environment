add_executable(xlog_tests test_main.cpp)
target_link_libraries(xlog_tests PRIVATE xlog)
target_compile_options(xlog_tests PRIVATE
    -Wall -Wextra -Wconversion -Wsign-conversion -Wpedantic -Werror
)
add_test(NAME xlog_tests COMMAND xlog_tests)
