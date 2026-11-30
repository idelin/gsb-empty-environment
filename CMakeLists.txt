cmake_minimum_required(VERSION 3.16)

# The sandbox's /usr/bin/ar shim depends on xcode-select. Prefer the
# CommandLineTools archiver when it is present so a plain configure works.
if(EXISTS "/Library/Developer/CommandLineTools/usr/bin/ar")
    set(CMAKE_AR "/Library/Developer/CommandLineTools/usr/bin/ar"
        CACHE FILEPATH "" FORCE)
    set(CMAKE_CXX_COMPILER_AR "/Library/Developer/CommandLineTools/usr/bin/ar"
        CACHE FILEPATH "" FORCE)
    set(CMAKE_RANLIB "/Library/Developer/CommandLineTools/usr/bin/ranlib"
        CACHE FILEPATH "" FORCE)
    set(CMAKE_CXX_COMPILER_RANLIB
        "/Library/Developer/CommandLineTools/usr/bin/ranlib"
        CACHE FILEPATH "" FORCE)
endif()

project(wireguard_noise CXX)

set(CMAKE_CXX_STANDARD 17)
set(CMAKE_CXX_STANDARD_REQUIRED ON)
set(CMAKE_CXX_EXTENSIONS OFF)

find_package(Threads REQUIRED)

add_library(wg_noise STATIC
    src/cookie.cpp
    src/crypto_reference.cpp
    src/handshake.cpp
    src/messages.cpp
    src/noise.cpp
    src/replay.cpp
    src/session.cpp
    src/tai64n.cpp
)

target_include_directories(wg_noise PUBLIC ${CMAKE_CURRENT_SOURCE_DIR}/include)
target_link_libraries(wg_noise PUBLIC Threads::Threads)
target_compile_options(wg_noise PRIVATE
    -Wall -Wextra -Wconversion -Werror
)

add_executable(wg_tests tests/test_main.cpp)
target_link_libraries(wg_tests PRIVATE wg_noise)
target_compile_options(wg_tests PRIVATE
    -Wall -Wextra -Wconversion -Werror
)

enable_testing()
add_test(NAME wg_tests COMMAND wg_tests)
