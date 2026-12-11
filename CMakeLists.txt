cmake_minimum_required(VERSION 3.20)

project(gsb_svd VERSION 1.0.0 LANGUAGES CXX)

option(GSB_SVD_BUILD_TESTS "Build the self-contained test suite" ON)
option(GSB_SVD_BUILD_BENCHMARK "Build the benchmark executable" ON)

if(NOT CMAKE_BUILD_TYPE AND NOT CMAKE_CONFIGURATION_TYPES)
    set(CMAKE_BUILD_TYPE Release CACHE STRING "Build type" FORCE)
endif()

# A CommandLineTools-only macOS installation can put a clang wrapper in PATH
# while CMake discovers the system ar/ranlib stubs. Prefer the archive tools
# belonging to the selected compiler when they are available.
if(APPLE)
    execute_process(
        COMMAND ${CMAKE_CXX_COMPILER} --print-prog-name=ar
        OUTPUT_VARIABLE _gsb_clang_ar
        OUTPUT_STRIP_TRAILING_WHITESPACE
    )
    execute_process(
        COMMAND ${CMAKE_CXX_COMPILER} --print-prog-name=ranlib
        OUTPUT_VARIABLE _gsb_clang_ranlib
        OUTPUT_STRIP_TRAILING_WHITESPACE
    )
    if(EXISTS "${_gsb_clang_ar}")
        set(CMAKE_AR "${_gsb_clang_ar}" CACHE FILEPATH "Archiver" FORCE)
    endif()
    if(EXISTS "${_gsb_clang_ranlib}")
        set(CMAKE_RANLIB "${_gsb_clang_ranlib}" CACHE FILEPATH
            "Archive indexer" FORCE)
    endif()
endif()

add_library(gsb_svd
    src/svd.cpp
)
add_library(GSB::SVD ALIAS gsb_svd)

target_compile_features(gsb_svd PUBLIC cxx_std_20)
target_include_directories(gsb_svd
    PUBLIC
        $<BUILD_INTERFACE:${CMAKE_CURRENT_SOURCE_DIR}/include>
        $<INSTALL_INTERFACE:include>
)

if(MSVC)
    target_compile_options(gsb_svd PRIVATE /W4)
else()
    target_compile_options(gsb_svd PRIVATE -Wall -Wextra -Wpedantic)
endif()

set_target_properties(gsb_svd PROPERTIES
    CXX_STANDARD 20
    CXX_STANDARD_REQUIRED ON
    CXX_EXTENSIONS OFF
    POSITION_INDEPENDENT_CODE ON
)

include(GNUInstallDirs)
install(TARGETS gsb_svd
    EXPORT GSB_SVD_TARGETS
    ARCHIVE DESTINATION ${CMAKE_INSTALL_LIBDIR}
    LIBRARY DESTINATION ${CMAKE_INSTALL_LIBDIR}
    RUNTIME DESTINATION ${CMAKE_INSTALL_BINDIR}
)
install(DIRECTORY include/ DESTINATION ${CMAKE_INSTALL_INCLUDEDIR})
install(EXPORT GSB_SVD_TARGETS
    FILE GSB_SVDTargets.cmake
    NAMESPACE GSB::
    DESTINATION ${CMAKE_INSTALL_LIBDIR}/cmake/GSB_SVD
)

if(GSB_SVD_BUILD_TESTS)
    enable_testing()
    add_executable(gsb_svd_tests tests/test_svd.cpp)
    target_link_libraries(gsb_svd_tests PRIVATE GSB::SVD)
    target_compile_features(gsb_svd_tests PRIVATE cxx_std_20)
    add_test(NAME gsb_svd_tests COMMAND gsb_svd_tests)
endif()

if(GSB_SVD_BUILD_BENCHMARK)
    add_executable(gsb_svd_benchmark benchmarks/benchmark.cpp)
    target_link_libraries(gsb_svd_benchmark PRIVATE GSB::SVD)
    target_compile_features(gsb_svd_benchmark PRIVATE cxx_std_20)
endif()
