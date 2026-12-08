cmake_minimum_required(VERSION 3.16)
project(w09_a258a88129 CXX)

set(CMAKE_CXX_STANDARD 17)
set(CMAKE_CXX_STANDARD_REQUIRED ON)
set(CMAKE_CXX_EXTENSIONS OFF)

if(NOT CMAKE_BUILD_TYPE AND NOT CMAKE_CONFIGURATION_TYPES)
    set(CMAKE_BUILD_TYPE Release CACHE STRING "Build type" FORCE)
endif()

# Some macOS sandboxed hosts ship /usr/bin/ar as an xcode-select shim that
# fails when no Xcode is selected. Prefer the archiver living next to the
# detected C++ compiler (the Command Line Tools toolchain), which is the
# matching and directly executable binary.
if(APPLE AND CMAKE_CXX_COMPILER)
    get_filename_component(_bpe_compiler_real "${CMAKE_CXX_COMPILER}" REALPATH)
    get_filename_component(_bpe_toolchain_bin "${_bpe_compiler_real}" DIRECTORY)
    if(EXISTS "${_bpe_toolchain_bin}/ar")
        set(CMAKE_AR "${_bpe_toolchain_bin}/ar" CACHE FILEPATH "Archiver" FORCE)
    endif()
    if(EXISTS "${_bpe_toolchain_bin}/ranlib")
        set(CMAKE_RANLIB "${_bpe_toolchain_bin}/ranlib" CACHE FILEPATH "Ranlib" FORCE)
    endif()
endif()

# ---------------------------------------------------------------------------
# Core engine: pure C++17 standard library, no third-party dependencies.
# ---------------------------------------------------------------------------
add_library(bpe_core STATIC
    src/bpe.cpp
    src/c_api.cpp
)
target_include_directories(bpe_core PUBLIC
    ${CMAKE_CURRENT_SOURCE_DIR}/include
)
target_compile_options(bpe_core PRIVATE
    $<$<CONFIG:Release>:-O3>
    -Wall -Wextra -Wpedantic -Wno-unused-parameter
)
set_target_properties(bpe_core PROPERTIES
    POSITION_INDEPENDENT_CODE ON
    CXX_VISIBILITY_PRESET hidden
)

# Shared library exposing the stable C ABI (for ctypes / host embedding).
add_library(bpe_shared SHARED
    src/bpe.cpp
    src/c_api.cpp
)
target_include_directories(bpe_shared PUBLIC
    ${CMAKE_CURRENT_SOURCE_DIR}/include
)
target_compile_definitions(bpe_shared PRIVATE BPE_BUILD_SHARED=1)
target_compile_options(bpe_shared PRIVATE
    $<$<CONFIG:Release>:-O3>
    -Wall -Wextra -Wpedantic -Wno-unused-parameter
)
set_target_properties(bpe_shared PROPERTIES
    OUTPUT_NAME bpe
    POSITION_INDEPENDENT_CODE ON
    CXX_VISIBILITY_PRESET hidden
    VISIBILITY_INLINES_HIDDEN ON
)

# Command line host.
add_executable(bpe_cli src/cli_main.cpp)
target_link_libraries(bpe_cli PRIVATE bpe_core)
target_compile_options(bpe_cli PRIVATE
    $<$<CONFIG:Release>:-O3>
    -Wall -Wextra -Wpedantic -Wno-unused-parameter
)
set_target_properties(bpe_cli PROPERTIES OUTPUT_NAME bpe)

# Differential / edge-case test suite (self-contained, no external deps).
enable_testing()
add_executable(bpe_tests tests/test_bpe.cpp)
target_link_libraries(bpe_tests PRIVATE bpe_core)
target_compile_options(bpe_tests PRIVATE
    -Wall -Wextra -Wpedantic -Wno-unused-parameter
)
add_test(NAME bpe_unit COMMAND bpe_tests)
set_tests_properties(bpe_unit PROPERTIES TIMEOUT 180)

# Optional independent end-to-end oracle (Node.js): drives the built CLI on
# generated 100k-rule fixtures and compares against a JS reference.
find_program(BPE_NODE_EXECUTABLE node)
if(BPE_NODE_EXECUTABLE)
    add_test(NAME bpe_node_e2e
        COMMAND ${BPE_NODE_EXECUTABLE}
                ${CMAKE_CURRENT_SOURCE_DIR}/tools/reference.mjs e2e)
    set_tests_properties(bpe_node_e2e PROPERTIES
        TIMEOUT 180
        ENVIRONMENT "BPE_CLI=$<TARGET_FILE:bpe_cli>")
endif()

# Throughput / speedup benchmark.
add_executable(bpe_bench benchmarks/bench_bpe.cpp)
target_link_libraries(bpe_bench PRIVATE bpe_core)
target_compile_options(bpe_bench PRIVATE
    $<$<CONFIG:Release>:-O3>
    -Wall -Wextra -Wpedantic -Wno-unused-parameter
)

# Scan-dominated regime benchmark: 100k random well-formed rules over a
# mixed multilingual/whitespace/repeat/invalid-byte stream.
add_executable(bpe_bench_random benchmarks/bench_random.cpp)
target_link_libraries(bpe_bench_random PRIVATE bpe_core)
target_compile_options(bpe_bench_random PRIVATE
    $<$<CONFIG:Release>:-O3>
    -Wall -Wextra -Wpedantic -Wno-unused-parameter
)
