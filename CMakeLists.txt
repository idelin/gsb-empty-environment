cmake_minimum_required(VERSION 3.16)
project(sparse_presolve VERSION 1.0.0 LANGUAGES CXX)

# Some managed macOS images expose /usr/bin/ar as an xcrun shim that cannot
# run without a full Xcode selection.  Prefer the matching CLT tools when they
# are present.
if(APPLE)
    if(EXISTS "/Library/Developer/CommandLineTools/usr/bin/ar")
        set(CMAKE_AR "/Library/Developer/CommandLineTools/usr/bin/ar"
            CACHE FILEPATH "Archiver" FORCE)
    endif()
    if(EXISTS "/Library/Developer/CommandLineTools/usr/bin/ranlib")
        set(CMAKE_RANLIB "/Library/Developer/CommandLineTools/usr/bin/ranlib"
            CACHE FILEPATH "Ranlib" FORCE)
    endif()
endif()

set(CMAKE_CXX_STANDARD 20)
set(CMAKE_CXX_STANDARD_REQUIRED ON)
set(CMAKE_CXX_EXTENSIONS OFF)

option(SPARSE_PRESOLVE_BUILD_TESTS "Build unit and reference tests" ON)
option(SPARSE_PRESOLVE_BUILD_CLI "Build the MPS command-line tool" ON)
option(SPARSE_PRESOLVE_BUILD_BENCHMARKS "Build the large-model benchmark" ON)

add_library(sparse_presolve
    src/presolve.cpp
    src/mps.cpp
)
add_library(sparse_presolve::sparse_presolve ALIAS sparse_presolve)

target_include_directories(sparse_presolve
    PUBLIC
        $<BUILD_INTERFACE:${CMAKE_CURRENT_SOURCE_DIR}/include>
        $<INSTALL_INTERFACE:include>
)

if(MSVC)
    target_compile_options(sparse_presolve PRIVATE /W4)
else()
    target_compile_options(sparse_presolve PRIVATE -Wall -Wextra -Wpedantic)
endif()

include(GNUInstallDirs)
install(TARGETS sparse_presolve
    EXPORT sparse_presolveTargets
    ARCHIVE DESTINATION ${CMAKE_INSTALL_LIBDIR}
    LIBRARY DESTINATION ${CMAKE_INSTALL_LIBDIR}
    RUNTIME DESTINATION ${CMAKE_INSTALL_BINDIR}
)
install(DIRECTORY include/ DESTINATION ${CMAKE_INSTALL_INCLUDEDIR})
install(EXPORT sparse_presolveTargets
    NAMESPACE sparse_presolve::
    DESTINATION ${CMAKE_INSTALL_LIBDIR}/cmake/sparse_presolve
)

if(SPARSE_PRESOLVE_BUILD_TESTS)
    enable_testing()
    add_executable(sparse_presolve_tests tests/test_presolve.cpp)
    target_link_libraries(sparse_presolve_tests PRIVATE sparse_presolve)
    add_test(NAME sparse_presolve_correctness
             COMMAND sparse_presolve_tests)

    add_executable(sparse_presolve_mps_tests tests/test_mps.cpp)
    target_link_libraries(sparse_presolve_mps_tests PRIVATE sparse_presolve)
    add_test(NAME sparse_presolve_mps
             COMMAND sparse_presolve_mps_tests)
endif()

if(SPARSE_PRESOLVE_BUILD_CLI)
    add_executable(sparse_presolve_cli apps/presolve_cli.cpp)
    target_link_libraries(sparse_presolve_cli PRIVATE sparse_presolve)
endif()

if(SPARSE_PRESOLVE_BUILD_BENCHMARKS)
    add_executable(sparse_presolve_benchmark bench/benchmark.cpp)
    target_link_libraries(sparse_presolve_benchmark PRIVATE sparse_presolve)
endif()
