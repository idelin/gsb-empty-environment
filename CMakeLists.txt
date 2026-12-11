cmake_minimum_required(VERSION 3.16)

# Some sandboxed macOS setups expose /usr/bin/ar as an xcode-select shim that
# fails when no active developer directory is configured.  Prefer the real
# Command Line Tools archiver when it is present (must be set before project()).
if(CMAKE_HOST_APPLE)
    if(EXISTS "/Library/Developer/CommandLineTools/usr/bin/ar")
        set(CMAKE_AR "/Library/Developer/CommandLineTools/usr/bin/ar"
            CACHE FILEPATH "Archiver" FORCE)
    endif()
    if(EXISTS "/Library/Developer/CommandLineTools/usr/bin/ranlib")
        set(CMAKE_RANLIB "/Library/Developer/CommandLineTools/usr/bin/ranlib"
            CACHE FILEPATH "Ranlib" FORCE)
    endif()
endif()

project(w12_202e0f3d17 CXX)

set(CMAKE_CXX_STANDARD 20)
set(CMAKE_CXX_STANDARD_REQUIRED ON)
set(CMAKE_CXX_EXTENSIONS OFF)

if(NOT CMAKE_BUILD_TYPE AND NOT CMAKE_CONFIGURATION_TYPES)
    set(CMAKE_BUILD_TYPE Release CACHE STRING "Build type" FORCE)
endif()

option(GSB_NATIVE_ARCH "Tune hot kernels for the build machine (-march=native)" ON)

add_library(gsb_moments STATIC
    src/moments.cpp
    src/c_api.cpp
)
target_include_directories(gsb_moments PUBLIC
    ${CMAKE_CURRENT_SOURCE_DIR}/include
)
set_target_properties(gsb_moments PROPERTIES
    POSITION_INDEPENDENT_CODE ON
    CXX_VISIBILITY_PRESET hidden
    VISIBILITY_INLINES_HIDDEN ON
)

add_library(gsb_c_shared SHARED
    src/moments.cpp
    src/c_api.cpp
)
target_include_directories(gsb_c_shared PUBLIC
    ${CMAKE_CURRENT_SOURCE_DIR}/include
)
target_compile_definitions(gsb_c_shared PRIVATE GSB_BUILD_SHARED=1)
set_target_properties(gsb_c_shared PROPERTIES
    CXX_VISIBILITY_PRESET hidden
    VISIBILITY_INLINES_HIDDEN ON
    OUTPUT_NAME gsb_moments
)

enable_testing()

add_executable(gsb_check tests/gsb_check.cpp)
target_link_libraries(gsb_check PRIVATE gsb_moments)
add_test(NAME gsb_properties COMMAND gsb_check check)

add_executable(gsb_bench tests/gsb_bench.cpp)
target_link_libraries(gsb_bench PRIVATE gsb_moments)

if(CMAKE_CXX_COMPILER_ID MATCHES "Clang|GNU")
    foreach(tgt gsb_moments gsb_c_shared gsb_check gsb_bench)
        target_compile_options(${tgt} PRIVATE
            -O3
            -Wall
            -Wextra
            -Wpedantic
        )
        if(GSB_NATIVE_ARCH)
            target_compile_options(${tgt} PRIVATE -march=native)
        endif()
    endforeach()
endif()

# Convenience target: run the throughput benchmark (not part of ctest).
add_custom_target(gsb_bench_run
    COMMAND gsb_bench 200000 32 3
    WORKING_DIRECTORY ${CMAKE_CURRENT_SOURCE_DIR}
    VERBATIM
)
