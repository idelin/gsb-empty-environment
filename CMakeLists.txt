cmake_minimum_required(VERSION 3.20)
if(APPLE AND NOT CMAKE_AR AND EXISTS "/Library/Developer/CommandLineTools/usr/bin/ar")
    set(CMAKE_AR "/Library/Developer/CommandLineTools/usr/bin/ar" CACHE FILEPATH "Archiver" FORCE)
    if(EXISTS "/Library/Developer/CommandLineTools/usr/bin/ranlib")
        set(CMAKE_RANLIB "/Library/Developer/CommandLineTools/usr/bin/ranlib"
            CACHE FILEPATH "Ranlib" FORCE)
    endif()
endif()

project(grib2_stream LANGUAGES CXX)

set(CMAKE_CXX_STANDARD 20)
set(CMAKE_CXX_STANDARD_REQUIRED ON)
set(CMAKE_CXX_EXTENSIONS OFF)

if(NOT CMAKE_BUILD_TYPE AND NOT CMAKE_CONFIGURATION_TYPES)
    set(CMAKE_BUILD_TYPE Release CACHE STRING "Build type" FORCE)
endif()

add_library(grib2_stream STATIC
    src/grib2_stream.cpp
)

target_include_directories(grib2_stream PUBLIC
    ${CMAKE_CURRENT_SOURCE_DIR}/include
)

target_compile_options(grib2_stream PRIVATE
    -Wall
    -Wextra
    -Wpedantic
    -Wshadow
    -Wconversion
    -Wsign-conversion
)

add_executable(grib2_cli tools/grib2_cli.cpp)
target_link_libraries(grib2_cli PRIVATE grib2_stream)
target_compile_options(grib2_cli PRIVATE
    -Wall -Wextra -Wpedantic -Wshadow
)

add_executable(grib2_bench tools/grib2_bench.cpp)
target_link_libraries(grib2_bench PRIVATE grib2_stream)
target_compile_options(grib2_bench PRIVATE
    -Wall -Wextra -Wpedantic -Wshadow
)

add_executable(grib2_example examples/stream_example.cpp)
target_link_libraries(grib2_example PRIVATE grib2_stream)
target_compile_options(grib2_example PRIVATE
    -Wall -Wextra -Wpedantic -Wshadow
)

enable_testing()

add_executable(grib2_stream_tests tests/grib2_stream_test.cpp)
target_link_libraries(grib2_stream_tests PRIVATE grib2_stream)
target_compile_options(grib2_stream_tests PRIVATE
    -Wall -Wextra -Wpedantic -Wshadow -Wconversion -Wsign-conversion
)

add_test(NAME grib2_stream_tests COMMAND grib2_stream_tests)
