cmake_minimum_required(VERSION 3.16)
project(w02_b3d0f21051 CXX)
set(CMAKE_CXX_STANDARD 17)
set(CMAKE_CXX_STANDARD_REQUIRED ON)
set(CMAKE_CXX_EXTENSIONS OFF)

get_filename_component(GSB_CXX_COMPILER_REAL "${CMAKE_CXX_COMPILER}" REALPATH)
get_filename_component(GSB_CXX_COMPILER_DIR "${GSB_CXX_COMPILER_REAL}" DIRECTORY)
if(EXISTS "${GSB_CXX_COMPILER_DIR}/ar")
    set(CMAKE_AR "${GSB_CXX_COMPILER_DIR}/ar")
endif()
if(EXISTS "${GSB_CXX_COMPILER_DIR}/ranlib")
    set(CMAKE_RANLIB "${GSB_CXX_COMPILER_DIR}/ranlib")
endif()

option(GSB_BUILD_TESTS "Build GSB unit tests" ON)

add_library(gsb_core STATIC
    src/common.cpp
    src/sha1.cpp
    src/hmac_sha1.cpp
    src/rtsp.cpp
    src/srtp.cpp
    src/srtcp.cpp
)

target_include_directories(gsb_core PUBLIC
    ${CMAKE_CURRENT_SOURCE_DIR}/include
)

target_compile_features(gsb_core PUBLIC cxx_std_17)
target_compile_options(gsb_core PRIVATE
    -std=c++17
    -Wall
    -Wextra
    -Wconversion
    -Werror
)

if(GSB_BUILD_TESTS)
    enable_testing()
    add_executable(gsb_tests tests/test_main.cpp)
    target_link_libraries(gsb_tests PRIVATE gsb_core)
    target_compile_features(gsb_tests PRIVATE cxx_std_17)
    target_compile_options(gsb_tests PRIVATE
        -std=c++17
        -Wall
        -Wextra
        -Wconversion
        -Werror
    )
    add_test(NAME gsb_unit_tests COMMAND gsb_tests)
endif()
