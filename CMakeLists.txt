cmake_minimum_required(VERSION 3.16)
project(matstream VERSION 1.0.0 LANGUAGES CXX)

set(CMAKE_CXX_STANDARD 17)
set(CMAKE_CXX_STANDARD_REQUIRED ON)
set(CMAKE_CXX_EXTENSIONS OFF)

if(NOT CMAKE_BUILD_TYPE AND NOT CMAKE_CONFIGURATION_TYPES)
    set(CMAKE_BUILD_TYPE Release CACHE STRING "Build type" FORCE)
endif()

add_library(matstream STATIC src/matstream.cpp)
add_library(matstream::matstream ALIAS matstream)
target_include_directories(matstream
    PUBLIC
        $<BUILD_INTERFACE:${CMAKE_CURRENT_SOURCE_DIR}/include>
        $<INSTALL_INTERFACE:include>)
target_compile_features(matstream PUBLIC cxx_std_17)
if(MSVC)
    target_compile_options(matstream PRIVATE /W4)
else()
    target_compile_options(matstream PRIVATE -Wall -Wextra -Wpedantic)
endif()

option(MATSTREAM_BUILD_TESTS "Build matstream regression tests" ON)
option(MATSTREAM_BUILD_BENCHMARK "Build the streaming benchmark" ON)

if(MATSTREAM_BUILD_TESTS)
    enable_testing()
    add_executable(matstream_tests tests/test_matstream.cpp)
    target_link_libraries(matstream_tests PRIVATE matstream)
    add_test(NAME matstream_tests COMMAND matstream_tests)
endif()

if(MATSTREAM_BUILD_BENCHMARK)
    add_executable(matstream_benchmark benchmarks/benchmark.cpp)
    target_link_libraries(matstream_benchmark PRIVATE matstream)
endif()

include(GNUInstallDirs)
include(CMakePackageConfigHelpers)
install(TARGETS matstream EXPORT matstreamTargets
    ARCHIVE DESTINATION ${CMAKE_INSTALL_LIBDIR}
    LIBRARY DESTINATION ${CMAKE_INSTALL_LIBDIR}
    RUNTIME DESTINATION ${CMAKE_INSTALL_BINDIR})
install(DIRECTORY include/ DESTINATION ${CMAKE_INSTALL_INCLUDEDIR})
install(EXPORT matstreamTargets
    NAMESPACE matstream::
    FILE matstreamTargets.cmake
    DESTINATION ${CMAKE_INSTALL_LIBDIR}/cmake/matstream)
configure_package_config_file(
    cmake/matstreamConfig.cmake.in
    ${CMAKE_CURRENT_BINARY_DIR}/matstreamConfig.cmake
    INSTALL_DESTINATION ${CMAKE_INSTALL_LIBDIR}/cmake/matstream)
write_basic_package_version_file(
    ${CMAKE_CURRENT_BINARY_DIR}/matstreamConfigVersion.cmake
    VERSION ${PROJECT_VERSION}
    COMPATIBILITY SameMajorVersion)
install(FILES
    ${CMAKE_CURRENT_BINARY_DIR}/matstreamConfig.cmake
    ${CMAKE_CURRENT_BINARY_DIR}/matstreamConfigVersion.cmake
    DESTINATION ${CMAKE_INSTALL_LIBDIR}/cmake/matstream)
