cmake_minimum_required(VERSION 3.16)
project(w03_d2303eb079 CXX)

set(CMAKE_CXX_STANDARD 17)
set(CMAKE_CXX_STANDARD_REQUIRED ON)
set(CMAKE_CXX_EXTENSIONS OFF)

# Some minimal macOS build sandboxes expose only the xcode-select "ar"/"ranlib"
# shims under /usr/bin, which fail when no active developer directory is set,
# while the real Command Line Tools binaries are present. Prefer those when the
# detected archiver is the shim path. This is a no-op on other platforms.
if(APPLE)
    set(_QCOW2_CLT_BIN "/Library/Developer/CommandLineTools/usr/bin")
    if(EXISTS "${_QCOW2_CLT_BIN}/ar" AND CMAKE_AR MATCHES "^/usr/bin/ar$")
        set(CMAKE_AR "${_QCOW2_CLT_BIN}/ar" CACHE FILEPATH "Archiver" FORCE)
    endif()
    if(EXISTS "${_QCOW2_CLT_BIN}/ranlib" AND CMAKE_RANLIB MATCHES "^/usr/bin/ranlib$")
        set(CMAKE_RANLIB "${_QCOW2_CLT_BIN}/ranlib" CACHE FILEPATH "Ranlib" FORCE)
    endif()
endif()

if(NOT CMAKE_BUILD_TYPE AND NOT CMAKE_CONFIGURATION_TYPES)
    set(CMAKE_BUILD_TYPE Debug CACHE STRING "Build type" FORCE)
endif()

add_library(qcow2_security STATIC
    src/qcow2_inspector.cpp
)
target_include_directories(qcow2_security PUBLIC
    ${CMAKE_CURRENT_SOURCE_DIR}/include
)
target_compile_features(qcow2_security PUBLIC cxx_std_17)

if(CMAKE_CXX_COMPILER_ID MATCHES "Clang|GNU")
    target_compile_options(qcow2_security PRIVATE -Wall -Wextra -Wpedantic -Wshadow)
endif()

option(QCOW2_SECURITY_BUILD_CLI "Build the qcow2-inspect command line tool" ON)
option(QCOW2_SECURITY_BUILD_TESTS "Build the zero-dependency unit tests" ON)

if(QCOW2_SECURITY_BUILD_CLI)
    add_executable(qcow2-inspect tools/qcow2_inspect_cli.cpp)
    target_link_libraries(qcow2-inspect PRIVATE qcow2_security)
    if(CMAKE_CXX_COMPILER_ID MATCHES "Clang|GNU")
        target_compile_options(qcow2-inspect PRIVATE -Wall -Wextra -Wpedantic -Wshadow)
    endif()
endif()

if(QCOW2_SECURITY_BUILD_TESTS)
    enable_testing()
    add_executable(qcow2_security_tests tests/qcow2_security_tests.cpp)
    target_link_libraries(qcow2_security_tests PRIVATE qcow2_security)
    if(CMAKE_CXX_COMPILER_ID MATCHES "Clang|GNU")
        target_compile_options(qcow2_security_tests PRIVATE -Wall -Wextra -Wpedantic -Wshadow)
    endif()
    add_test(NAME qcow2_security_tests
             COMMAND qcow2_security_tests)
endif()
