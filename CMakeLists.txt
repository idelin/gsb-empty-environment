cmake_minimum_required(VERSION 3.16)

project(persistent_homology
    VERSION 1.0.0
    DESCRIPTION "Exact finite-field persistent homology for low-dimensional filtered complexes"
    LANGUAGES CXX)

set(CMAKE_CXX_STANDARD 20)
set(CMAKE_CXX_STANDARD_REQUIRED ON)
set(CMAKE_CXX_EXTENSIONS OFF)

# Some macOS command-line-only environments have a nonfunctional xcrun shim
# at /usr/bin/ar.  Prefer the real Command Line Tools archiver when present.
if(APPLE)
    if(EXISTS "/Library/Developer/CommandLineTools/usr/bin/ar" AND
       (NOT CMAKE_AR OR CMAKE_AR STREQUAL "/usr/bin/ar"))
        set(CMAKE_AR "/Library/Developer/CommandLineTools/usr/bin/ar"
            CACHE FILEPATH "Archiver" FORCE)
    endif()
    if(EXISTS "/Library/Developer/CommandLineTools/usr/bin/ranlib" AND
       (NOT CMAKE_RANLIB OR CMAKE_RANLIB STREQUAL "/usr/bin/ranlib"))
        set(CMAKE_RANLIB "/Library/Developer/CommandLineTools/usr/bin/ranlib"
            CACHE FILEPATH "Ranlib" FORCE)
    endif()
endif()

option(GSB_BUILD_TESTS "Build the library tests" ON)
option(GSB_BUILD_BENCHMARKS "Build the performance benchmark" OFF)

add_library(persistent_homology
    src/persistent_homology.cpp)
add_library(gsb::persistent_homology ALIAS persistent_homology)

target_include_directories(persistent_homology
    PUBLIC
        $<BUILD_INTERFACE:${CMAKE_CURRENT_SOURCE_DIR}/include>
        $<INSTALL_INTERFACE:include>)
target_compile_features(persistent_homology PUBLIC cxx_std_20)

if(CMAKE_CXX_COMPILER_ID MATCHES "Clang|GNU")
    target_compile_options(persistent_homology PRIVATE
        -Wall -Wextra -Wpedantic)
endif()

include(GNUInstallDirs)
include(CMakePackageConfigHelpers)

configure_package_config_file(
    cmake/persistent_homologyConfig.cmake.in
    "${CMAKE_CURRENT_BINARY_DIR}/persistent_homologyConfig.cmake"
    INSTALL_DESTINATION ${CMAKE_INSTALL_LIBDIR}/cmake/persistent_homology)
write_basic_package_version_file(
    "${CMAKE_CURRENT_BINARY_DIR}/persistent_homologyConfigVersion.cmake"
    VERSION ${PROJECT_VERSION}
    COMPATIBILITY SameMajorVersion)

install(TARGETS persistent_homology
    EXPORT persistent_homologyTargets
    ARCHIVE DESTINATION ${CMAKE_INSTALL_LIBDIR}
    LIBRARY DESTINATION ${CMAKE_INSTALL_LIBDIR}
    RUNTIME DESTINATION ${CMAKE_INSTALL_BINDIR})
install(DIRECTORY include/ DESTINATION ${CMAKE_INSTALL_INCLUDEDIR})
install(EXPORT persistent_homologyTargets
    FILE persistent_homologyTargets.cmake
    NAMESPACE gsb::
    DESTINATION ${CMAKE_INSTALL_LIBDIR}/cmake/persistent_homology)
install(FILES
    "${CMAKE_CURRENT_BINARY_DIR}/persistent_homologyConfig.cmake"
    "${CMAKE_CURRENT_BINARY_DIR}/persistent_homologyConfigVersion.cmake"
    DESTINATION ${CMAKE_INSTALL_LIBDIR}/cmake/persistent_homology)

if(GSB_BUILD_TESTS)
    enable_testing()
    add_executable(persistent_homology_tests
        tests/test_persistent_homology.cpp)
    target_link_libraries(persistent_homology_tests
        PRIVATE gsb::persistent_homology)
    add_test(NAME persistent_homology_tests
        COMMAND persistent_homology_tests)
endif()

if(GSB_BUILD_BENCHMARKS)
    add_executable(persistent_homology_bench
        benchmarks/benchmark.cpp)
    target_link_libraries(persistent_homology_bench
        PRIVATE gsb::persistent_homology)
endif()
