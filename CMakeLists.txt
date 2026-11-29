cmake_minimum_required(VERSION 3.16)
project(ps_246bee73b3 CXX)
set(CMAKE_CXX_STANDARD 17)
set(CMAKE_CXX_STANDARD_REQUIRED ON)
set(CMAKE_CXX_EXTENSIONS OFF)

add_library(scsi_pr STATIC
    src/pr.cpp
)
target_include_directories(scsi_pr PUBLIC
    ${CMAKE_CURRENT_SOURCE_DIR}/include
)
target_compile_options(scsi_pr PRIVATE
    -Wall
    -Wextra
    -Wconversion
    -Wsign-conversion
    -Wpedantic
    -Wshadow
    -Werror
)

add_executable(test_pr
    tests/test_pr.cpp
)
target_link_libraries(test_pr PRIVATE scsi_pr)
target_compile_options(test_pr PRIVATE
    -Wall
    -Wextra
    -Wconversion
    -Wsign-conversion
    -Wpedantic
    -Wshadow
    -Werror
)

add_executable(target_flow
    examples/target_flow.cpp
)
target_link_libraries(target_flow PRIVATE scsi_pr)
target_compile_options(target_flow PRIVATE
    -Wall
    -Wextra
    -Wconversion
    -Wsign-conversion
    -Wpedantic
    -Wshadow
    -Werror
)

enable_testing()
add_test(NAME persistent_reservation_tests COMMAND test_pr)
