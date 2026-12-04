cmake_minimum_required(VERSION 3.16)
project(w05_5ed0854cad LANGUAGES CXX)

set(CMAKE_CXX_STANDARD 17)
set(CMAKE_CXX_STANDARD_REQUIRED ON)
set(CMAKE_CXX_EXTENSIONS OFF)

set(THREADS_PREFER_PTHREAD_FLAG ON)
find_package(Threads REQUIRED)

if(APPLE)
    get_filename_component(_scmi_cxx_real_path "${CMAKE_CXX_COMPILER}" REALPATH)
    get_filename_component(_scmi_toolchain_bin "${_scmi_cxx_real_path}" DIRECTORY)
    find_program(SCMI_AR_PROGRAM
        NAMES ar
        HINTS "${_scmi_toolchain_bin}" /Library/Developer/CommandLineTools/usr/bin
        NO_DEFAULT_PATH)
    find_program(SCMI_RANLIB_PROGRAM
        NAMES ranlib
        HINTS "${_scmi_toolchain_bin}" /Library/Developer/CommandLineTools/usr/bin
        NO_DEFAULT_PATH)
    if(SCMI_AR_PROGRAM)
        set(CMAKE_AR "${SCMI_AR_PROGRAM}" CACHE FILEPATH "Static archive tool" FORCE)
    endif()
    if(SCMI_RANLIB_PROGRAM)
        set(CMAKE_RANLIB "${SCMI_RANLIB_PROGRAM}" CACHE FILEPATH "Archive index tool" FORCE)
    endif()
    unset(_scmi_cxx_real_path)
    unset(_scmi_toolchain_bin)
endif()

if(NOT CMAKE_BUILD_TYPE AND NOT CMAKE_CONFIGURATION_TYPES)
    set(CMAKE_BUILD_TYPE Release CACHE STRING "Build type" FORCE)
endif()

add_library(scmi_arbitrator STATIC
    src/arbitrator.cpp
    include/scmi/arbitrator.hpp
)

target_include_directories(scmi_arbitrator PUBLIC
    $<BUILD_INTERFACE:${CMAKE_CURRENT_SOURCE_DIR}/include>
)
target_compile_features(scmi_arbitrator PUBLIC cxx_std_17)
target_link_libraries(scmi_arbitrator PUBLIC Threads::Threads)

if(MSVC)
    target_compile_options(scmi_arbitrator PRIVATE /W4 /permissive-)
else()
    target_compile_options(scmi_arbitrator PRIVATE -Wall -Wextra -Wpedantic)
endif()

enable_testing()

add_executable(scmi_arbitrator_tests tests/test_arbitrator.cpp)
target_link_libraries(scmi_arbitrator_tests PRIVATE scmi_arbitrator)

if(MSVC)
    target_compile_options(scmi_arbitrator_tests PRIVATE /W4 /permissive-)
else()
    target_compile_options(scmi_arbitrator_tests PRIVATE -Wall -Wextra -Wpedantic)
endif()

add_test(
    NAME scmi_arbitrator_units
    COMMAND scmi_arbitrator_tests
)
