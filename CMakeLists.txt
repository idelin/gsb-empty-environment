cmake_minimum_required(VERSION 3.16)
project(ps_5638f5c35d CXX)
set(CMAKE_CXX_STANDARD 17)
set(CMAKE_CXX_STANDARD_REQUIRED ON)
set(CMAKE_CXX_EXTENSIONS OFF)

add_library(pimsm STATIC
    src/pim_sm.cpp
)
target_include_directories(pimsm PUBLIC
    ${CMAKE_CURRENT_SOURCE_DIR}/include
)
target_compile_options(pimsm PRIVATE
    $<$<CXX_COMPILER_ID:GNU,Clang>:-Wall -Wextra -Wpedantic>
)

enable_testing()

add_executable(pim_topology_test
    tests/pim_topology_test.cpp
)
target_link_libraries(pim_topology_test PRIVATE pimsm)
target_compile_options(pim_topology_test PRIVATE
    $<$<CXX_COMPILER_ID:GNU,Clang>:-Wall -Wextra -Wpedantic>
)
add_test(NAME pim_topology_test COMMAND pim_topology_test)

add_executable(pim_unit_test
    tests/pim_unit_test.cpp
)
target_link_libraries(pim_unit_test PRIVATE pimsm)
target_compile_options(pim_unit_test PRIVATE
    $<$<CXX_COMPILER_ID:GNU,Clang>:-Wall -Wextra -Wpedantic>
)
add_test(NAME pim_unit_test COMMAND pim_unit_test)
