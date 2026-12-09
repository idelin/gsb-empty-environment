cmake_minimum_required(VERSION 3.16)
project(stdf4_stream LANGUAGES CXX)

set(CMAKE_CXX_STANDARD 17)
set(CMAKE_CXX_STANDARD_REQUIRED ON)
set(CMAKE_CXX_EXTENSIONS OFF)

if(APPLE AND CMAKE_CXX_COMPILER_ID MATCHES "Clang")
    execute_process(
        COMMAND "${CMAKE_CXX_COMPILER}" -print-prog-name=ar
        OUTPUT_VARIABLE STDF4_NATIVE_AR
        OUTPUT_STRIP_TRAILING_WHITESPACE
        ERROR_QUIET)
    execute_process(
        COMMAND "${CMAKE_CXX_COMPILER}" -print-prog-name=ranlib
        OUTPUT_VARIABLE STDF4_NATIVE_RANLIB
        OUTPUT_STRIP_TRAILING_WHITESPACE
        ERROR_QUIET)
    if(STDF4_NATIVE_AR MATCHES "^/" AND EXISTS "${STDF4_NATIVE_AR}")
        set(CMAKE_AR "${STDF4_NATIVE_AR}" CACHE FILEPATH "Archiver used by stdf4" FORCE)
    endif()
    if(STDF4_NATIVE_RANLIB MATCHES "^/" AND EXISTS "${STDF4_NATIVE_RANLIB}")
        set(CMAKE_RANLIB "${STDF4_NATIVE_RANLIB}" CACHE FILEPATH "Ranlib used by stdf4" FORCE)
    endif()
endif()

if(NOT CMAKE_BUILD_TYPE AND NOT CMAKE_CONFIGURATION_TYPES)
    set(CMAKE_BUILD_TYPE Release CACHE STRING "Build type" FORCE)
endif()

add_library(stdf4 STATIC
    src/stdf4.cpp
    src/stdf4_fast.cpp
)
target_include_directories(stdf4 PUBLIC
    ${CMAKE_CURRENT_SOURCE_DIR}/include
)
target_compile_options(stdf4 PRIVATE
    $<$<CXX_COMPILER_ID:Clang,GNU>:-Wall>
    $<$<CXX_COMPILER_ID:Clang,GNU>:-Wextra>
    $<$<CXX_COMPILER_ID:Clang,GNU>:-Wpedantic>
)

add_executable(stdf4_test tests/stdf4_test.cpp)
target_link_libraries(stdf4_test PRIVATE stdf4)
target_compile_options(stdf4_test PRIVATE
    $<$<CXX_COMPILER_ID:Clang,GNU>:-Wall>
    $<$<CXX_COMPILER_ID:Clang,GNU>:-Wextra>
    $<$<CXX_COMPILER_ID:Clang,GNU>:-Wpedantic>
)

add_executable(stdf4_bench tests/benchmark.cpp)
target_link_libraries(stdf4_bench PRIVATE stdf4)
target_compile_options(stdf4_bench PRIVATE
    $<$<CXX_COMPILER_ID:Clang,GNU>:-Wall>
    $<$<CXX_COMPILER_ID:Clang,GNU>:-Wextra>
    $<$<CXX_COMPILER_ID:Clang,GNU>:-Wpedantic>
)

add_executable(stdf_dump tools/stdf_dump.cpp)
target_link_libraries(stdf_dump PRIVATE stdf4)
target_compile_options(stdf_dump PRIVATE
    $<$<CXX_COMPILER_ID:Clang,GNU>:-Wall>
    $<$<CXX_COMPILER_ID:Clang,GNU>:-Wextra>
    $<$<CXX_COMPILER_ID:Clang,GNU>:-Wpedantic>
)

enable_testing()
add_test(NAME stdf4_unit_tests COMMAND stdf4_test)
add_test(NAME stdf4_bench_smoke
    COMMAND stdf4_bench --bytes 67108864 --chunk 65536 --events 1 --min-mbps 280)
set_tests_properties(stdf4_bench_smoke PROPERTIES TIMEOUT 120)
add_test(NAME stdf4_memory_budget
    COMMAND stdf4_bench --pattern tiny --bytes 1073741824 --chunk 65536
            --events 1 --max-rss-mib 64)
set_tests_properties(stdf4_memory_budget PROPERTIES TIMEOUT 120)
