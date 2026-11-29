cmake_minimum_required(VERSION 3.16)
project(ps_e27b937327 CXX)
set(CMAKE_CXX_STANDARD 17)
set(CMAKE_CXX_STANDARD_REQUIRED ON)
set(CMAKE_CXX_EXTENSIONS OFF)

# The deliverable must compile with zero warnings under the strict flag set.
add_library(pcache_writeback STATIC src/writeback.cpp)
target_include_directories(pcache_writeback PUBLIC
    ${CMAKE_CURRENT_SOURCE_DIR}/include)
target_compile_options(pcache_writeback PRIVATE
    -Wall -Wextra -Wconversion -Werror)

enable_testing()
add_executable(pcache_tests tests/test_writeback.cpp)
target_link_libraries(pcache_tests PRIVATE pcache_writeback)
target_compile_options(pcache_tests PRIVATE
    -Wall -Wextra -Wconversion -Werror)
add_test(NAME pcache_tests COMMAND pcache_tests)
