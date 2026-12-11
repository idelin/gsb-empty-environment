cmake_minimum_required(VERSION 3.20)

# Some minimal macOS execution environments expose /usr/bin/ar as an
# xcode-select launcher without an active developer directory. Prefer the
# real Command Line Tools archiver when it is present. This workaround only
# applies when building this repository as the top-level project.
if(APPLE AND CMAKE_SOURCE_DIR STREQUAL CMAKE_CURRENT_SOURCE_DIR)
    set(_rtps_command_line_tools_bin "/Library/Developer/CommandLineTools/usr/bin")
    if(EXISTS "${_rtps_command_line_tools_bin}/ar")
        set(CMAKE_AR "${_rtps_command_line_tools_bin}/ar" CACHE FILEPATH "Archiver" FORCE)
    endif()
    if(EXISTS "${_rtps_command_line_tools_bin}/ranlib")
        set(CMAKE_RANLIB "${_rtps_command_line_tools_bin}/ranlib" CACHE FILEPATH "Ranlib" FORCE)
    endif()
endif()

project(rtps_stream
    VERSION 1.0.0
    DESCRIPTION "Zero-dependency streaming RTPS 2.5 decoder"
    LANGUAGES CXX
)

set(CMAKE_CXX_STANDARD 20)
set(CMAKE_CXX_STANDARD_REQUIRED ON)
set(CMAKE_CXX_EXTENSIONS OFF)

if(NOT CMAKE_BUILD_TYPE AND NOT CMAKE_CONFIGURATION_TYPES)
    set(CMAKE_BUILD_TYPE Release CACHE STRING "Build type" FORCE)
endif()

option(RTPS_STREAM_BUILD_TESTS "Build RTPS stream decoder tests" ON)
option(RTPS_STREAM_BUILD_TOOLS "Build RTPS dump and benchmark tools" ON)

add_library(rtps_stream
    src/rtps_stream.cpp
)

add_library(rtps_stream::rtps_stream ALIAS rtps_stream)

target_include_directories(rtps_stream
    PUBLIC
        "$<BUILD_INTERFACE:${CMAKE_CURRENT_SOURCE_DIR}/include>"
        "$<INSTALL_INTERFACE:include>"
)

target_compile_features(rtps_stream PUBLIC cxx_std_20)

if(CMAKE_CXX_COMPILER_ID MATCHES "GNU|Clang|AppleClang")
    target_compile_options(rtps_stream PRIVATE
        -Wall
        -Wextra
        -Wpedantic
        -Wconversion
        -Wsign-conversion
    )
elseif(MSVC)
    target_compile_options(rtps_stream PRIVATE /W4 /permissive-)
endif()

if(RTPS_STREAM_BUILD_TOOLS)
    add_executable(rtps_dump tools/rtps_dump.cpp)
    target_link_libraries(rtps_dump PRIVATE rtps_stream::rtps_stream)
    target_compile_features(rtps_dump PRIVATE cxx_std_20)

    add_executable(rtps_bench tools/rtps_bench.cpp)
    target_link_libraries(rtps_bench PRIVATE rtps_stream::rtps_stream)
    target_compile_features(rtps_bench PRIVATE cxx_std_20)

    if(CMAKE_CXX_COMPILER_ID MATCHES "GNU|Clang|AppleClang")
        target_compile_options(rtps_dump PRIVATE -Wall -Wextra -Wpedantic)
        target_compile_options(rtps_bench PRIVATE -Wall -Wextra -Wpedantic)
    endif()
endif()

if(RTPS_STREAM_BUILD_TESTS)
    enable_testing()
    add_executable(rtps_tests tests/test_rtps_stream.cpp)
    target_link_libraries(rtps_tests PRIVATE rtps_stream::rtps_stream)
    target_compile_features(rtps_tests PRIVATE cxx_std_20)
    if(CMAKE_CXX_COMPILER_ID MATCHES "GNU|Clang|AppleClang")
        target_compile_options(rtps_tests PRIVATE -Wall -Wextra -Wpedantic)
    endif()
    add_test(NAME rtps_stream_unit COMMAND rtps_tests)

    if(RTPS_STREAM_BUILD_TOOLS)
        add_test(
            NAME rtps_bench_smoke
            COMMAND rtps_bench --bytes 8388608 --chunk 4096
        )
        set_tests_properties(rtps_bench_smoke PROPERTIES TIMEOUT 30)
    endif()
endif()

include(GNUInstallDirs)
install(TARGETS rtps_stream
    EXPORT rtps_streamTargets
    ARCHIVE DESTINATION ${CMAKE_INSTALL_LIBDIR}
    LIBRARY DESTINATION ${CMAKE_INSTALL_LIBDIR}
    RUNTIME DESTINATION ${CMAKE_INSTALL_BINDIR}
)
install(DIRECTORY include/rtps_stream
    DESTINATION ${CMAKE_INSTALL_INCLUDEDIR}
)
install(EXPORT rtps_streamTargets
    NAMESPACE rtps_stream::
    DESTINATION ${CMAKE_INSTALL_LIBDIR}/cmake/rtps_stream
)
