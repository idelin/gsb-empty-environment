cmake_minimum_required(VERSION 3.16)
project(w11_21dd177a66 LANGUAGES CXX)

set(CMAKE_CXX_STANDARD 20)
set(CMAKE_CXX_STANDARD_REQUIRED ON)
set(CMAKE_CXX_EXTENSIONS OFF)

add_library(streaming_mi INTERFACE)
add_library(streaming_mi::streaming_mi ALIAS streaming_mi)
target_include_directories(
    streaming_mi
    INTERFACE
        $<BUILD_INTERFACE:${CMAKE_CURRENT_SOURCE_DIR}/include>
        $<INSTALL_INTERFACE:include>)
target_compile_features(streaming_mi INTERFACE cxx_std_20)

include(CTest)
if(BUILD_TESTING)
    add_executable(streaming_mi_tests tests/test_streaming_mi.cpp)
    target_link_libraries(streaming_mi_tests PRIVATE streaming_mi)
    add_test(NAME streaming_mi_tests COMMAND streaming_mi_tests)
endif()
