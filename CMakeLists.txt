cmake_minimum_required(VERSION 3.16)

# Some restricted macOS evaluation images expose /usr/bin/ar and
# /usr/bin/ranlib as xcode-select shims that fail without an active developer
# directory, while the real Command Line Tools binaries live under
# /Library/Developer/CommandLineTools. Point CMake at the real archiver
# before project()/language detection so static archives build out of the
# box. This is a no-op on other platforms or when the CLT path is absent.
if(APPLE AND EXISTS "/Library/Developer/CommandLineTools/usr/bin/ar")
    set(CMAKE_AR "/Library/Developer/CommandLineTools/usr/bin/ar"
        CACHE FILEPATH "Static archiver")
    if(EXISTS "/Library/Developer/CommandLineTools/usr/bin/ranlib")
        set(CMAKE_RANLIB "/Library/Developer/CommandLineTools/usr/bin/ranlib"
            CACHE FILEPATH "Static archive indexer")
    endif()
endif()

project(w05_5fc911337c CXX)
set(CMAKE_CXX_STANDARD 17)
set(CMAKE_CXX_STANDARD_REQUIRED ON)
set(CMAKE_CXX_EXTENSIONS OFF)
set(CMAKE_EXPORT_COMPILE_COMMANDS ON)

if(NOT CMAKE_BUILD_TYPE AND NOT CMAKE_CONFIGURATION_TYPES)
    set(CMAKE_BUILD_TYPE RelWithDebInfo CACHE STRING "Build type" FORCE)
endif()

# Embeddable static library: only the C++17 standard library is used.
add_library(spirv_audit STATIC
    src/spirv_audit.cpp
)
target_include_directories(spirv_audit PUBLIC
    ${CMAKE_CURRENT_SOURCE_DIR}/include
)
if(MSVC)
    target_compile_options(spirv_audit PRIVATE /W4 /permissive-)
else()
    target_compile_options(spirv_audit PRIVATE -Wall -Wextra -Wpedantic)
endif()

# Command-line admission front-end.
add_executable(spirv_audit_cli src/cli.cpp)
target_link_libraries(spirv_audit_cli PRIVATE spirv_audit)
if(NOT MSVC)
    target_compile_options(spirv_audit_cli PRIVATE -Wall -Wextra -Wpedantic)
endif()

# Unit test binary with a built-in minimal assertion framework.
add_executable(spirv_audit_tests
    tests/test_spirv_audit.cpp
    src/spirv_audit.cpp
)
target_include_directories(spirv_audit_tests PRIVATE
    ${CMAKE_CURRENT_SOURCE_DIR}/include
    ${CMAKE_CURRENT_SOURCE_DIR}/tests
)
if(NOT MSVC)
    target_compile_options(spirv_audit_tests PRIVATE -Wall -Wextra -Wpedantic
        -Wno-unused-const-variable)
endif()

# Fixture corpus generator used by the CLI smoke test.
add_executable(spv_fixture_gen tools/gen_fixtures.cpp)
target_include_directories(spv_fixture_gen PRIVATE
    ${CMAKE_CURRENT_SOURCE_DIR}/tests
    ${CMAKE_CURRENT_SOURCE_DIR}/include
)
if(NOT MSVC)
    target_compile_options(spv_fixture_gen PRIVATE -Wall -Wextra -Wpedantic)
endif()

enable_testing()

add_test(NAME unit_tests
    COMMAND spirv_audit_tests
    WORKING_DIRECTORY ${CMAKE_BINARY_DIR}
)

add_test(NAME cli_smoke
    COMMAND sh ${CMAKE_CURRENT_SOURCE_DIR}/tests/cli_smoke.sh
            $<TARGET_FILE:spirv_audit_cli>
            $<TARGET_FILE:spv_fixture_gen>
            ${CMAKE_BINARY_DIR}/fixtures
    WORKING_DIRECTORY ${CMAKE_BINARY_DIR}
)
