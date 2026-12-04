cmake_minimum_required(VERSION 3.16)
project(ps_2e0061bd5d CXX)

set(CMAKE_CXX_STANDARD 17)
set(CMAKE_CXX_STANDARD_REQUIRED ON)
set(CMAKE_CXX_EXTENSIONS OFF)

# The library is required to build warning-free under the strict flag set.
set(PTAN_STRICT_WARNINGS
    -Wall
    -Wextra
    -Wconversion
    -Werror)

add_library(ptananalyzer STATIC
    src/Analysis.cpp
)
target_include_directories(ptananalyzer PUBLIC
    ${CMAKE_CURRENT_SOURCE_DIR}/include
)
target_compile_features(ptananalyzer PUBLIC cxx_std_17)
target_compile_options(ptananalyzer PRIVATE ${PTAN_STRICT_WARNINGS})

add_executable(ptan_tests
    tests/main.cpp
    tests/test_hand.cpp
    tests/test_sparse.cpp
    tests/test_equivalence.cpp
)
target_include_directories(ptan_tests PRIVATE
    ${CMAKE_CURRENT_SOURCE_DIR}/include
    ${CMAKE_CURRENT_SOURCE_DIR}/tests
)
target_link_libraries(ptan_tests PRIVATE ptananalyzer)
target_compile_options(ptan_tests PRIVATE ${PTAN_STRICT_WARNINGS})

add_executable(ptan_demo examples/demo.cpp)
target_include_directories(ptan_demo PRIVATE
    ${CMAKE_CURRENT_SOURCE_DIR}/include
)
target_link_libraries(ptan_demo PRIVATE ptananalyzer)
target_compile_options(ptan_demo PRIVATE ${PTAN_STRICT_WARNINGS})

enable_testing()
add_test(NAME ptan_unit_tests COMMAND ptan_tests)
add_test(NAME ptan_demo_smoke COMMAND ptan_demo)
