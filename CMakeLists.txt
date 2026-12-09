cmake_minimum_required(VERSION 3.16)
project(w09_adb999525c CXX)
set(CMAKE_CXX_STANDARD 20)
set(CMAKE_CXX_STANDARD_REQUIRED ON)
set(CMAKE_CXX_EXTENSIONS OFF)

if(NOT CMAKE_BUILD_TYPE AND NOT CMAKE_CONFIGURATION_TYPES)
    set(CMAKE_BUILD_TYPE Release CACHE STRING "Build type" FORCE)
endif()

add_library(gsb_wavelet INTERFACE)
target_include_directories(gsb_wavelet INTERFACE
    "${CMAKE_CURRENT_SOURCE_DIR}/include")

if(CMAKE_CXX_COMPILER_ID MATCHES "Clang|GNU")
    add_library(gsb_wavelet_warnings INTERFACE)
    target_compile_options(gsb_wavelet_warnings INTERFACE
        -Wall -Wextra -Wpedantic -Wshadow)
    target_link_libraries(gsb_wavelet INTERFACE gsb_wavelet_warnings)
endif()

enable_testing()

add_executable(gsb_tests tests/test_wavelet.cpp)
target_link_libraries(gsb_tests PRIVATE gsb_wavelet)
add_test(NAME gsb_tests COMMAND gsb_tests)

add_executable(gsb_bench bench/bench_wavelet.cpp)
target_link_libraries(gsb_bench PRIVATE gsb_wavelet)

add_executable(gsb_example examples/basic_usage.cpp)
target_link_libraries(gsb_example PRIVATE gsb_wavelet)

option(GSB_ENABLE_SANITIZERS "Build tests with AddressSanitizer and UndefinedBehaviorSanitizer" OFF)
if(GSB_ENABLE_SANITIZERS)
    target_compile_options(gsb_tests PRIVATE
        -fsanitize=address,undefined -fno-omit-frame-pointer -g)
    target_link_options(gsb_tests PRIVATE
        -fsanitize=address,undefined)
endif()
