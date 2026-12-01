cmake_minimum_required(VERSION 3.16)

if(CMAKE_HOST_APPLE AND NOT DEFINED CMAKE_AR AND
   EXISTS "/Library/Developer/CommandLineTools/usr/bin/ar")
    set(CMAKE_AR "/Library/Developer/CommandLineTools/usr/bin/ar"
        CACHE FILEPATH "Static archive tool" FORCE)
    set(CMAKE_RANLIB "/Library/Developer/CommandLineTools/usr/bin/ranlib"
        CACHE FILEPATH "Static library index tool" FORCE)
endif()

project(tls13_guard CXX)

set(CMAKE_CXX_STANDARD 17)
set(CMAKE_CXX_STANDARD_REQUIRED ON)
set(CMAKE_CXX_EXTENSIONS OFF)

add_library(tls13_guard STATIC
    src/status.cpp
    src/security.cpp
    src/records.cpp
    src/handshake.cpp
    src/guard.cpp
)

target_include_directories(tls13_guard PUBLIC
    ${CMAKE_CURRENT_SOURCE_DIR}/include
)

target_compile_options(tls13_guard PRIVATE
    -std=c++17
    -Wall
    -Wextra
    -Wconversion
    -Werror
)

add_executable(tls13_guard_tests
    tests/test_tls13_guard.cpp
)

target_link_libraries(tls13_guard_tests PRIVATE tls13_guard)

target_compile_options(tls13_guard_tests PRIVATE
    -std=c++17
    -Wall
    -Wextra
    -Wconversion
    -Werror
)

enable_testing()
add_test(NAME tls13_guard_unit_tests COMMAND tls13_guard_tests)
