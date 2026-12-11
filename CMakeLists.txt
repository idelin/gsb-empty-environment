cmake_minimum_required(VERSION 3.16)

# In command-line-only macOS installations /usr/bin/ar and /usr/bin/ranlib
# can be xcrun shims that fail when no Xcode GUI/toolchain is selected.  The
# Command Line Tools copies are self-contained, so prefer them when present.
if(APPLE)
    foreach(tool ar ranlib)
        if(EXISTS "/Library/Developer/CommandLineTools/usr/bin/${tool}")
            string(TOUPPER "${tool}" tool_upper)
            set(CMAKE_${tool_upper}
                "/Library/Developer/CommandLineTools/usr/bin/${tool}"
                CACHE FILEPATH "Archiver" FORCE)
        endif()
    endforeach()
endif()

project(sparse_robust_optimizer VERSION 1.0.0 LANGUAGES CXX)

if(APPLE AND EXISTS "/Library/Developer/CommandLineTools/usr/bin/ar")
    set(CMAKE_AR
        "/Library/Developer/CommandLineTools/usr/bin/ar"
        CACHE FILEPATH "Archiver" FORCE)
    set(CMAKE_RANLIB
        "/Library/Developer/CommandLineTools/usr/bin/ranlib"
        CACHE FILEPATH "Archiver indexer" FORCE)
    set(CMAKE_CXX_ARCHIVE_CREATE
        "<CMAKE_AR> qc <TARGET> <LINK_FLAGS> <OBJECTS>")
    set(CMAKE_CXX_ARCHIVE_APPEND
        "<CMAKE_AR> q <TARGET> <LINK_FLAGS> <OBJECTS>")
    set(CMAKE_CXX_ARCHIVE_FINISH "<CMAKE_RANLIB> <TARGET>")
endif()

set(CMAKE_CXX_STANDARD 20)
set(CMAKE_CXX_STANDARD_REQUIRED ON)
set(CMAKE_CXX_EXTENSIONS OFF)

option(SBA_BUILD_TESTS "Build the self-contained test programs" ON)
option(SBA_BUILD_EXAMPLES "Build the example programs" ON)
option(SBA_BUILD_BENCHMARKS "Build the optional large sparse benchmark" OFF)

add_library(sparse_ba src/sparse_ba.cpp)
add_library(sparse_ba::sparse_ba ALIAS sparse_ba)
add_library(robust_optimizer ALIAS sparse_ba)
add_library(sba ALIAS sparse_ba)
add_library(numerical_optimizer ALIAS sparse_ba)

target_include_directories(
    sparse_ba
    PUBLIC
        $<BUILD_INTERFACE:${CMAKE_CURRENT_SOURCE_DIR}/include>
        $<INSTALL_INTERFACE:include>)

target_compile_features(sparse_ba PUBLIC cxx_std_20)
set_target_properties(sparse_ba PROPERTIES
    CXX_EXTENSIONS OFF
    POSITION_INDEPENDENT_CODE ON)

if(MSVC)
    target_compile_options(sparse_ba PRIVATE /W4 /permissive-)
else()
    target_compile_options(sparse_ba PRIVATE -Wall -Wextra -Wpedantic)
endif()

if(SBA_BUILD_TESTS)
    enable_testing()
    add_executable(sparse_ba_tests tests/test_sparse_ba.cpp)
    target_link_libraries(sparse_ba_tests PRIVATE sparse_ba::sparse_ba)
    add_test(NAME sparse_ba_tests COMMAND sparse_ba_tests)
endif()

if(SBA_BUILD_EXAMPLES)
    add_executable(sparse_ba_example examples/bundle_adjustment.cpp)
    target_link_libraries(sparse_ba_example PRIVATE sparse_ba::sparse_ba)
endif()

if(SBA_BUILD_BENCHMARKS)
    add_executable(sparse_ba_benchmark benchmarks/large_sparse.cpp)
    target_link_libraries(sparse_ba_benchmark PRIVATE sparse_ba::sparse_ba)
endif()

include(GNUInstallDirs)
include(CMakePackageConfigHelpers)
install(TARGETS sparse_ba
    EXPORT sparse_ba_targets
    ARCHIVE DESTINATION ${CMAKE_INSTALL_LIBDIR}
    LIBRARY DESTINATION ${CMAKE_INSTALL_LIBDIR}
    RUNTIME DESTINATION ${CMAKE_INSTALL_BINDIR})
install(DIRECTORY include/ DESTINATION ${CMAKE_INSTALL_INCLUDEDIR})
install(EXPORT sparse_ba_targets
    FILE sparse_baTargets.cmake
    NAMESPACE sparse_ba::
    DESTINATION ${CMAKE_INSTALL_LIBDIR}/cmake/sparse_ba)
configure_package_config_file(
    cmake/sparse_baConfig.cmake.in
    "${CMAKE_CURRENT_BINARY_DIR}/sparse_baConfig.cmake"
    INSTALL_DESTINATION ${CMAKE_INSTALL_LIBDIR}/cmake/sparse_ba)
write_basic_package_version_file(
    "${CMAKE_CURRENT_BINARY_DIR}/sparse_baConfigVersion.cmake"
    VERSION ${PROJECT_VERSION}
    COMPATIBILITY SameMajorVersion)
install(FILES
    "${CMAKE_CURRENT_BINARY_DIR}/sparse_baConfig.cmake"
    "${CMAKE_CURRENT_BINARY_DIR}/sparse_baConfigVersion.cmake"
    DESTINATION ${CMAKE_INSTALL_LIBDIR}/cmake/sparse_ba)

