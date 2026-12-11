cmake_minimum_required(VERSION 3.20)

if(APPLE AND EXISTS "/Library/Developer/CommandLineTools/usr/bin/ar")
    set(CMAKE_AR "/Library/Developer/CommandLineTools/usr/bin/ar"
        CACHE FILEPATH "Archiver" FORCE)
    set(CMAKE_RANLIB "/Library/Developer/CommandLineTools/usr/bin/ranlib"
        CACHE FILEPATH "Ranlib" FORCE)
endif()

project(bufr_stream
    VERSION 1.0.0
    DESCRIPTION "Zero-dependency streaming BUFR edition 4 decoder"
    LANGUAGES CXX)

include(GNUInstallDirs)

set(CMAKE_CXX_STANDARD 20)
set(CMAKE_CXX_STANDARD_REQUIRED ON)
set(CMAKE_CXX_EXTENSIONS OFF)

if(APPLE AND EXISTS "/Library/Developer/CommandLineTools/usr/bin/ar")
    set(CMAKE_CXX_ARCHIVE_CREATE
        "\"/Library/Developer/CommandLineTools/usr/bin/ar\" qc <TARGET> <OBJECTS>")
    set(CMAKE_CXX_ARCHIVE_FINISH
        "\"/Library/Developer/CommandLineTools/usr/bin/ranlib\" <TARGET>")
endif()

if(NOT CMAKE_BUILD_TYPE AND NOT CMAKE_CONFIGURATION_TYPES)
    set(CMAKE_BUILD_TYPE Release CACHE STRING "Build type" FORCE)
endif()

add_library(bufr_stream STATIC
    include/bufr_stream/bufr.hpp
    src/table_registry.cpp
    src/parser.cpp
    src/stream.cpp)

add_library(bufr::stream ALIAS bufr_stream)

target_include_directories(bufr_stream PUBLIC
    "$<BUILD_INTERFACE:${CMAKE_CURRENT_SOURCE_DIR}/include>"
    "$<INSTALL_INTERFACE:${CMAKE_INSTALL_INCLUDEDIR}>")

target_compile_features(bufr_stream PUBLIC cxx_std_20)
set_target_properties(bufr_stream PROPERTIES
    POSITION_INDEPENDENT_CODE ON
    EXPORT_NAME stream)

if(CMAKE_CXX_COMPILER_ID MATCHES "Clang|GNU")
    target_compile_options(bufr_stream PRIVATE
        -Wall -Wextra -Wpedantic -Wno-unused-parameter)
endif()

option(BUFR_STREAM_BUILD_TESTS "Build BUFR stream tests" ON)
if(BUFR_STREAM_BUILD_TESTS)
    enable_testing()
    add_executable(bufr_selftest tests/bufr_selftest.cpp)
    target_link_libraries(bufr_selftest PRIVATE bufr::stream)
    if(CMAKE_CXX_COMPILER_ID MATCHES "Clang|GNU")
        target_compile_options(bufr_selftest PRIVATE -Wall -Wextra -Wpedantic)
    endif()
    add_test(NAME bufr_selftest COMMAND bufr_selftest)
endif()

add_executable(bufr_bench tools/bufr_bench.cpp)
target_link_libraries(bufr_bench PRIVATE bufr::stream)
if(CMAKE_CXX_COMPILER_ID MATCHES "Clang|GNU")
    target_compile_options(bufr_bench PRIVATE -Wall -Wextra -Wpedantic)
endif()

add_executable(bufr_quickstart examples/quickstart.cpp)
target_link_libraries(bufr_quickstart PRIVATE bufr::stream)
if(CMAKE_CXX_COMPILER_ID MATCHES "Clang|GNU")
    target_compile_options(bufr_quickstart PRIVATE -Wall -Wextra -Wpedantic)
endif()

install(TARGETS bufr_stream EXPORT bufr_streamTargets
    ARCHIVE DESTINATION "${CMAKE_INSTALL_LIBDIR}"
    LIBRARY DESTINATION "${CMAKE_INSTALL_LIBDIR}")
install(FILES include/bufr_stream/bufr.hpp
    DESTINATION "${CMAKE_INSTALL_INCLUDEDIR}/bufr_stream")

include(CMakePackageConfigHelpers)

install(EXPORT bufr_streamTargets
    FILE bufr_streamTargets.cmake
    NAMESPACE bufr::
    DESTINATION "${CMAKE_INSTALL_LIBDIR}/cmake/bufr_stream")

configure_package_config_file(
    "${CMAKE_CURRENT_SOURCE_DIR}/cmake/bufr_streamConfig.cmake.in"
    "${CMAKE_CURRENT_BINARY_DIR}/bufr_streamConfig.cmake"
    INSTALL_DESTINATION "${CMAKE_INSTALL_LIBDIR}/cmake/bufr_stream")

write_basic_package_version_file(
    "${CMAKE_CURRENT_BINARY_DIR}/bufr_streamConfigVersion.cmake"
    VERSION "${PROJECT_VERSION}"
    COMPATIBILITY SameMajorVersion)

install(FILES
    "${CMAKE_CURRENT_BINARY_DIR}/bufr_streamConfig.cmake"
    "${CMAKE_CURRENT_BINARY_DIR}/bufr_streamConfigVersion.cmake"
    DESTINATION "${CMAKE_INSTALL_LIBDIR}/cmake/bufr_stream")
