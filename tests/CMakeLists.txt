add_executable(extsort_tests
    test_main.cpp
    test_basic.cpp
    test_edge.cpp
    test_budget.cpp
    test_resilience.cpp
    test_loser_tree.cpp
    test_lifecycle.cpp
)
target_link_libraries(extsort_tests PRIVATE extsort)
target_include_directories(extsort_tests PRIVATE
    ${CMAKE_CURRENT_SOURCE_DIR}
    ${CMAKE_SOURCE_DIR}/src
)
target_compile_options(extsort_tests PRIVATE
    -Wall -Wextra -Wconversion -Werror -pedantic
)
add_test(NAME extsort_tests COMMAND extsort_tests)
