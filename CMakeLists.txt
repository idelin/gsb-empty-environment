cmake_minimum_required(VERSION 3.16)
project(gsb_exact_polynomial LANGUAGES CXX)

set(CMAKE_CXX_STANDARD 20)
set(CMAKE_CXX_STANDARD_REQUIRED ON)
set(CMAKE_CXX_EXTENSIONS OFF)
set(CMAKE_EXPORT_COMPILE_COMMANDS ON)

if(NOT CMAKE_BUILD_TYPE AND NOT CMAKE_CONFIGURATION_TYPES)
    set(CMAKE_BUILD_TYPE Release CACHE STRING "Build type" FORCE)
endif()

add_library(gsb INTERFACE)
target_include_directories(gsb INTERFACE
    $<BUILD_INTERFACE:${CMAKE_CURRENT_SOURCE_DIR}/include>
    $<INSTALL_INTERFACE:include>)

add_executable(gsb_tests tests/test_gsb.cpp)
target_link_libraries(gsb_tests PRIVATE gsb)
target_compile_options(gsb_tests PRIVATE
    -Wall -Wextra -Wpedantic -Wno-unused-function)

add_executable(gsb_bench bench/bench_gsb.cpp)
target_link_libraries(gsb_bench PRIVATE gsb)
target_compile_options(gsb_bench PRIVATE
    -O3 -DNDEBUG -Wall -Wextra -Wno-unused-function)

add_executable(gsb_example examples/basic.cpp)
target_link_libraries(gsb_example PRIVATE gsb)
target_compile_options(gsb_example PRIVATE -Wall -Wextra -Wno-unused-function)

enable_testing()
add_test(NAME functional_and_fuzz COMMAND gsb_tests)

# Optional sanitizer target:
# cmake -S . -B build-asan -DCMAKE_BUILD_TYPE=Debug \
#   -DCMAKE_CXX_FLAGS="-fsanitize=address,undefined -fno-omit-frame-pointer"
# cmake --build build-asan && ctest --test-dir build-asan --output-on-failure
