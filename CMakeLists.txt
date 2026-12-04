cmake_minimum_required(VERSION 3.16)
project(ipsec_replay LANGUAGES CXX)

set(CMAKE_CXX_STANDARD 17)
set(CMAKE_CXX_STANDARD_REQUIRED ON)
set(CMAKE_CXX_EXTENSIONS OFF)

if(NOT CMAKE_BUILD_TYPE AND NOT CMAKE_CONFIGURATION_TYPES)
    set(CMAKE_BUILD_TYPE Release CACHE STRING "Build type" FORCE)
endif()

find_package(Threads REQUIRED)

add_library(ipsec_replay STATIC
    src/replay_window.cpp
    src/esn.cpp
)
add_library(ipsec_replay::ipsec_replay ALIAS ipsec_replay)

target_include_directories(ipsec_replay PUBLIC
    ${CMAKE_CURRENT_SOURCE_DIR}/include
)
target_compile_options(ipsec_replay PRIVATE
    -Wall
    -Wextra
    -Wconversion
    -Werror
)
target_link_libraries(ipsec_replay PUBLIC Threads::Threads)

enable_testing()

add_executable(replay_tests tests/test_replay.cpp)
target_link_libraries(replay_tests PRIVATE ipsec_replay)
target_compile_options(replay_tests PRIVATE
    -Wall
    -Wextra
    -Wconversion
    -Werror
)

add_test(NAME replay_tests COMMAND replay_tests)
