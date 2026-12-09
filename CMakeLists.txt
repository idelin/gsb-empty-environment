cmake_minimum_required(VERSION 3.16)

if(APPLE)
    set(GSB_COMMAND_LINE_TOOLS_BIN "/Library/Developer/CommandLineTools/usr/bin")
    if(EXISTS "${GSB_COMMAND_LINE_TOOLS_BIN}/ar")
        set(CMAKE_AR "${GSB_COMMAND_LINE_TOOLS_BIN}/ar" CACHE FILEPATH "Static archive tool" FORCE)
        set(CMAKE_RANLIB "${GSB_COMMAND_LINE_TOOLS_BIN}/ranlib" CACHE FILEPATH "Static archive index tool" FORCE)
    endif()
endif()

project(w10b2_e8fc6c8acf CXX)
set(CMAKE_CXX_STANDARD 17)
set(CMAKE_CXX_STANDARD_REQUIRED ON)
set(CMAKE_POSITION_INDEPENDENT_CODE ON)

option(GSB_BUILD_TESTS "Build convolution tests" ON)
option(GSB_BUILD_BENCHMARK "Build convolution benchmark" ON)

add_library(gsb_conv STATIC src/convolution.cpp)
target_include_directories(gsb_conv PUBLIC
    $<BUILD_INTERFACE:${CMAKE_CURRENT_SOURCE_DIR}/include>
)
if(APPLE)
    target_link_libraries(gsb_conv PUBLIC "-framework Accelerate")
endif()

if(GSB_BUILD_TESTS)
    enable_testing()
    add_executable(gsb_tests tests/test_convolution.cpp)
    target_link_libraries(gsb_tests PRIVATE gsb_conv)
    add_test(NAME convolution_correctness COMMAND gsb_tests)
endif()

if(GSB_BUILD_BENCHMARK)
    add_executable(gsb_bench bench/benchmark.cpp)
    target_link_libraries(gsb_bench PRIVATE gsb_conv)
endif()
