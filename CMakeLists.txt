cmake_minimum_required(VERSION 3.16)

if(APPLE AND EXISTS "/Library/Developer/CommandLineTools/usr/bin/ar")
    set(CMAKE_AR "/Library/Developer/CommandLineTools/usr/bin/ar"
        CACHE FILEPATH "Archiver from Command Line Tools" FORCE)
    set(CMAKE_RANLIB "/Library/Developer/CommandLineTools/usr/bin/ranlib"
        CACHE FILEPATH "Ranlib from Command Line Tools" FORCE)
endif()

project(w02_d99506d569 CXX)

set(CMAKE_CXX_STANDARD 17)
set(CMAKE_CXX_STANDARD_REQUIRED ON)
set(CMAKE_CXX_EXTENSIONS OFF)

add_library(landlock_engine STATIC src/engine.cpp)
target_include_directories(landlock_engine PUBLIC
    ${CMAKE_CURRENT_SOURCE_DIR}/include)
target_compile_options(landlock_engine PRIVATE
    -std=c++17 -Wall -Wextra -Wconversion -Werror)

add_executable(landlock_tests tests/test_landlock_engine.cpp)
target_link_libraries(landlock_tests PRIVATE landlock_engine)
target_compile_options(landlock_tests PRIVATE
    -std=c++17 -Wall -Wextra -Wconversion -Werror)

enable_testing()
add_test(NAME landlock_unit_tests COMMAND landlock_tests)
