cmake_minimum_required(VERSION 3.20)
project(cbi_compact_bijection VERSION 1.0.0 LANGUAGES CXX)

# On minimal/headless macOS setups the xcode-select shims under /usr/bin
# (ar, ranlib, ...) can fail even though the real Command Line Tools
# binaries exist.  Prefer the real archiver/ranlib when present so the
# project builds with a plain `cmake -S . -B build && cmake --build`.
if(APPLE)
    foreach(_cbi_clt_root
            "$ENV{DEVELOPER_DIR}"
            "/Library/Developer/CommandLineTools")
        if(_cbi_clt_root AND EXISTS "${_cbi_clt_root}/usr/bin/ar")
            set(CMAKE_AR "${_cbi_clt_root}/usr/bin/ar" CACHE FILEPATH
                "Static library archiver" FORCE)
            if(EXISTS "${_cbi_clt_root}/usr/bin/ranlib")
                set(CMAKE_RANLIB "${_cbi_clt_root}/usr/bin/ranlib" CACHE FILEPATH
                    "Static library ranlib" FORCE)
            endif()
            break()
        endif()
    endforeach()
endif()

# ---------------------------------------------------------------------------
# Compact Bijective Index (CBI) - dependency-free C++20 static bijection index
# ---------------------------------------------------------------------------

set(CMAKE_CXX_STANDARD 20)
set(CMAKE_CXX_STANDARD_REQUIRED ON)
set(CMAKE_CXX_EXTENSIONS OFF)

if(NOT CMAKE_BUILD_TYPE AND NOT CMAKE_CONFIGURATION_TYPES)
    set(CMAKE_BUILD_TYPE Release CACHE STRING "Build type" FORCE)
endif()

set(CMAKE_EXPORT_COMPILE_COMMANDS ON)

option(CBI_BUILD_TESTS "Build the CTest correctness/stress suite" ON)
option(CBI_BUILD_BENCH "Build the throughput benchmark" ON)
option(CBI_BUILD_EXAMPLES "Build the usage example" ON)
option(CBI_SANITIZE "Build with AddressSanitizer + UndefinedBehaviorSanitizer" OFF)
option(CBI_NATIVE_ARCH "Tune code generation for the host CPU (-march=native)" ON)

if(CBI_SANITIZE)
    message(STATUS "CBI: enabling ASan + UBSan (fatal on UB)")
    add_compile_options(-fsanitize=address,undefined -fno-omit-frame-pointer
                        -fno-sanitize-recover=all)
    add_link_options(-fsanitize=address,undefined)
    if(NOT CMAKE_BUILD_TYPE MATCHES "Debug|RelWithDebInfo")
        set(CMAKE_BUILD_TYPE RelWithDebInfo CACHE STRING "Build type" FORCE)
    endif()
endif()

if(CBI_NATIVE_ARCH)
    include(CheckCXXCompilerFlag)
    check_cxx_compiler_flag("-march=native" CBI_COMPILER_SUPPORTS_MARCH_NATIVE)
    if(CBI_COMPILER_SUPPORTS_MARCH_NATIVE)
        add_compile_options(-march=native)
        message(STATUS "CBI: using -march=native")
    endif()
endif()

add_library(cbi STATIC
    src/cbi.cpp
    src/cbi_c.cpp
)
add_library(cbi::cbi ALIAS cbi)

target_include_directories(cbi PUBLIC
    $<BUILD_INTERFACE:${CMAKE_CURRENT_SOURCE_DIR}/include>
    $<INSTALL_INTERFACE:include>
)
target_compile_features(cbi PUBLIC cxx_std_20)
target_compile_options(cbi PRIVATE
    -Wall -Wextra -Wpedantic -Wshadow -Wconversion
    -Wno-sign-conversion
)
set_target_properties(cbi PROPERTIES POSITION_INDEPENDENT_CODE ON)

include(GNUInstallDirs)
install(TARGETS cbi
    ARCHIVE DESTINATION ${CMAKE_INSTALL_LIBDIR}
    LIBRARY DESTINATION ${CMAKE_INSTALL_LIBDIR}
    RUNTIME DESTINATION ${CMAKE_INSTALL_BINDIR})
install(DIRECTORY include/cbi
    DESTINATION ${CMAKE_INSTALL_INCLUDEDIR})

if(CBI_BUILD_TESTS)
    enable_testing()
    add_executable(cbi_tests tests/test_main.cpp)
    target_link_libraries(cbi_tests PRIVATE cbi)
    target_compile_options(cbi_tests PRIVATE
        -Wall -Wextra -Wpedantic -Wshadow)
    add_test(NAME cbi_tests COMMAND cbi_tests)
    set_tests_properties(cbi_tests PROPERTIES
        TIMEOUT 600
        ENVIRONMENT "ASAN_OPTIONS=abort_on_error=1:detect_leaks=0;UBSAN_OPTIONS=halt_on_error=1:print_stacktrace=1")
endif()

if(CBI_BUILD_BENCH)
    add_executable(cbi_bench bench/bench.cpp)
    target_link_libraries(cbi_bench PRIVATE cbi)
    target_compile_options(cbi_bench PRIVATE
        -Wall -Wextra -Wpedantic -Wshadow)
endif()

if(CBI_BUILD_EXAMPLES)
    add_executable(cbi_example examples/basic_example.cpp)
    target_link_libraries(cbi_example PRIVATE cbi)
    target_compile_options(cbi_example PRIVATE
        -Wall -Wextra -Wpedantic -Wshadow)
endif()
