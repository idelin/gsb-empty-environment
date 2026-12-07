cmake_minimum_required(VERSION 3.16)
project(w08_f0478862cd CXX)
set(CMAKE_CXX_STANDARD 17)
set(CMAKE_CXX_STANDARD_REQUIRED ON)
set(CMAKE_CXX_EXTENSIONS OFF)

# OBJECT library keeps the arbitration logic in its own translation unit and
# links it directly into consumers without invoking a static archiver.
add_library(parisc20_protection OBJECT
    src/protection.cpp
)
target_include_directories(parisc20_protection
    PUBLIC ${CMAKE_CURRENT_SOURCE_DIR}/include
)

enable_testing()

add_executable(parisc20_tests
    tests/test_main.cpp
    tests/test_space_synthesis.cpp
    tests/test_pid_write_disable.cpp
    tests/test_gateway.cpp
    tests/test_mtsp.cpp
)
target_include_directories(parisc20_tests
    PRIVATE ${CMAKE_CURRENT_SOURCE_DIR}/tests
)
target_link_libraries(parisc20_tests
    PRIVATE parisc20_protection
)

if(MSVC)
    target_compile_options(parisc20_protection PRIVATE /W4)
    target_compile_options(parisc20_tests PRIVATE /W4)
else()
    target_compile_options(parisc20_protection PRIVATE
        -Wall -Wextra -Wpedantic -Werror)
    target_compile_options(parisc20_tests PRIVATE
        -Wall -Wextra -Wpedantic -Werror)
endif()

add_test(NAME parisc20_unit_tests COMMAND parisc20_tests)
