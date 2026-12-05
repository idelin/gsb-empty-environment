cmake_minimum_required(VERSION 3.16)
if(APPLE AND NOT CMAKE_AR AND EXISTS "/Library/Developer/CommandLineTools/usr/bin/ar")
    set(CMAKE_AR "/Library/Developer/CommandLineTools/usr/bin/ar" CACHE FILEPATH "Static library archiver" FORCE)
    set(CMAKE_RANLIB "/Library/Developer/CommandLineTools/usr/bin/ranlib" CACHE FILEPATH "Static library indexer" FORCE)
endif()

project(jpake_p256 CXX)
set(CMAKE_CXX_STANDARD 17)
set(CMAKE_CXX_STANDARD_REQUIRED ON)
set(CMAKE_CXX_EXTENSIONS OFF)

if(NOT CMAKE_BUILD_TYPE AND NOT CMAKE_CONFIGURATION_TYPES)
    set(CMAKE_BUILD_TYPE Release CACHE STRING "Build type" FORCE)
endif()

add_library(jpake STATIC
    src/error.cpp
    src/sha256.cpp
    src/random.cpp
    src/p256.cpp
    src/jpake.cpp
)

target_include_directories(jpake PUBLIC
    ${CMAKE_CURRENT_SOURCE_DIR}/include
)

target_compile_options(jpake PRIVATE
    -Wall
    -Wextra
    -Wpedantic
    -Wshadow
    -Wconversion
    -Wsign-conversion
)

add_executable(jpake_tests tests/jpake_tests.cpp)
target_link_libraries(jpake_tests PRIVATE jpake)

target_compile_options(jpake_tests PRIVATE
    -Wall
    -Wextra
    -Wpedantic
    -Wshadow
    -Wconversion
    -Wsign-conversion
)

add_executable(jpake_demo examples/jpake_demo.cpp)
target_link_libraries(jpake_demo PRIVATE jpake)

target_compile_options(jpake_demo PRIVATE
    -Wall
    -Wextra
    -Wpedantic
    -Wshadow
    -Wconversion
    -Wsign-conversion
)

enable_testing()
add_test(NAME jpake_tests COMMAND jpake_tests)
