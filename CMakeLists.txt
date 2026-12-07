cmake_minimum_required(VERSION 3.16)
project(uwb_sts_guard VERSION 1.0.0 LANGUAGES CXX)

set(CMAKE_CXX_STANDARD 17)
set(CMAKE_CXX_STANDARD_REQUIRED ON)
set(CMAKE_CXX_EXTENSIONS OFF)
set(CMAKE_EXPORT_COMPILE_COMMANDS ON)

include(GNUInstallDirs)

option(UWB_STS_BUILD_TESTS "Build the uwb-sts unit test suite" ON)
option(UWB_STS_BUILD_EXAMPLES "Build the uwb-sts demo application" ON)
option(UWB_STS_WARNINGS_AS_ERRORS "Treat compiler warnings as errors" OFF)

# Some sandboxed macOS images expose /usr/bin/ar and /usr/bin/ranlib as
# xcode-select shims that fail when no active developer directory is set, even
# though the real Command Line Tools binutils are installed. Redirect the
# archive tools to the real binaries in that case. On normal toolchains the
# detected paths are left untouched.
if(APPLE)
    foreach(_uwb_tool ar ranlib)
        string(TOUPPER "${_uwb_tool}" _uwb_tool_upper)
        if(CMAKE_${_uwb_tool_upper} MATCHES "^/usr/bin/${_uwb_tool}$")
            set(_uwb_clt_tool "/Library/Developer/CommandLineTools/usr/bin/${_uwb_tool}")
            if(EXISTS "${_uwb_clt_tool}")
                set(CMAKE_${_uwb_tool_upper} "${_uwb_clt_tool}" CACHE FILEPATH
                    "Archive tool (real Command Line Tools binary)" FORCE)
            endif()
        endif()
    endforeach()
endif()

add_library(uwb_sts STATIC
    src/aes128.cpp
    src/codec.cpp
    src/drbg.cpp
    src/sts_config.cpp
    src/sts_sequence.cpp
    src/peer_state.cpp
    src/ranging_guard.cpp
    src/verdict.cpp
)
add_library(uwb::sts ALIAS uwb_sts)

target_include_directories(uwb_sts PUBLIC
    $<BUILD_INTERFACE:${CMAKE_CURRENT_SOURCE_DIR}/include>
    $<INSTALL_INTERFACE:${CMAKE_INSTALL_INCLUDEDIR}>
)
target_compile_features(uwb_sts PUBLIC cxx_std_17)

if(CMAKE_CXX_COMPILER_ID MATCHES "Clang|GNU")
    target_compile_options(uwb_sts PRIVATE
        -Wall -Wextra -Wpedantic -Wshadow
        $<$<BOOL:${UWB_STS_WARNINGS_AS_ERRORS}>:-Werror>
    )
endif()

if(UWB_STS_BUILD_TESTS)
    enable_testing()
    add_executable(uwb_sts_tests
        tests/test_main.cpp
        tests/test_aes.cpp
        tests/test_drbg.cpp
        tests/test_config.cpp
        tests/test_guard.cpp
    )
    target_include_directories(uwb_sts_tests PRIVATE ${CMAKE_CURRENT_SOURCE_DIR}/tests)
    target_link_libraries(uwb_sts_tests PRIVATE uwb::sts)
    if(CMAKE_CXX_COMPILER_ID MATCHES "Clang|GNU")
        target_compile_options(uwb_sts_tests PRIVATE
            -Wall -Wextra -Wpedantic -Wshadow
            $<$<BOOL:${UWB_STS_WARNINGS_AS_ERRORS}>:-Werror>
        )
    endif()
    add_test(NAME uwb_sts_unit COMMAND uwb_sts_tests)
endif()

if(UWB_STS_BUILD_EXAMPLES)
    add_executable(uwb_sts_demo examples/demo_ranging.cpp)
    target_link_libraries(uwb_sts_demo PRIVATE uwb::sts)
    if(CMAKE_CXX_COMPILER_ID MATCHES "Clang|GNU")
        target_compile_options(uwb_sts_demo PRIVATE -Wall -Wextra -Wpedantic -Wshadow)
    endif()
endif()

install(TARGETS uwb_sts
    EXPORT UwbStsTargets
    ARCHIVE DESTINATION ${CMAKE_INSTALL_LIBDIR}
    LIBRARY DESTINATION ${CMAKE_INSTALL_LIBDIR}
    RUNTIME DESTINATION ${CMAKE_INSTALL_BINDIR}
)
install(DIRECTORY ${CMAKE_CURRENT_SOURCE_DIR}/include/uwb_sts
    DESTINATION ${CMAKE_INSTALL_INCLUDEDIR}
    FILES_MATCHING PATTERN "*.h"
)
install(EXPORT UwbStsTargets
    NAMESPACE uwb::
    FILE UwbStsTargets.cmake
    DESTINATION ${CMAKE_INSTALL_LIBDIR}/cmake/uwb-sts
)
include(CMakePackageConfigHelpers)
configure_package_config_file(
    ${CMAKE_CURRENT_SOURCE_DIR}/cmake/UwbStsConfig.cmake.in
    ${CMAKE_CURRENT_BINARY_DIR}/uwb-stsConfig.cmake
    INSTALL_DESTINATION ${CMAKE_INSTALL_LIBDIR}/cmake/uwb-sts
)
write_basic_package_version_file(
    ${CMAKE_CURRENT_BINARY_DIR}/uwb-stsConfigVersion.cmake
    VERSION ${PROJECT_VERSION}
    COMPATIBILITY SameMajorVersion
)
install(FILES
    ${CMAKE_CURRENT_BINARY_DIR}/uwb-stsConfig.cmake
    ${CMAKE_CURRENT_BINARY_DIR}/uwb-stsConfigVersion.cmake
    DESTINATION ${CMAKE_INSTALL_LIBDIR}/cmake/uwb-sts
)
