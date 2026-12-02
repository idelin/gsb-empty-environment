cmake_minimum_required(VERSION 3.16)
project(ps_9e224f870b CXX)
set(CMAKE_CXX_STANDARD 17)
set(CMAKE_CXX_STANDARD_REQUIRED ON)
set(CMAKE_CXX_EXTENSIONS OFF)

if(NOT CMAKE_BUILD_TYPE AND NOT CMAKE_CONFIGURATION_TYPES)
    set(CMAKE_BUILD_TYPE RelWithDebInfo CACHE STRING "Build type" FORCE)
endif()

option(ZMTPP_BUILD_TESTS "Build ZMTP library tests" ON)
option(ZMTPP_BUILD_EXAMPLES "Build ZMTP examples" ON)

add_library(zmtp STATIC
    src/types.cpp
    src/codec.cpp
    src/greeting.cpp
    src/command.cpp
    src/pipe.cpp
    src/session.cpp
    src/socket.cpp
    src/context.cpp
    src/proxy.cpp
)

target_include_directories(zmtp PUBLIC
    $<BUILD_INTERFACE:${CMAKE_CURRENT_SOURCE_DIR}/include>
)
target_compile_features(zmtp PUBLIC cxx_std_17)

if(CMAKE_CXX_COMPILER_ID MATCHES "GNU|Clang")
    target_compile_options(zmtp PRIVATE
        -Wall -Wextra -Wpedantic -Wshadow -Wnon-virtual-dtor
    )
endif()

enable_testing()

if(ZMTPP_BUILD_TESTS)
    add_subdirectory(tests)
endif()

if(ZMTPP_BUILD_EXAMPLES)
    add_subdirectory(examples)
endif()
