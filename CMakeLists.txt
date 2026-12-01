cmake_minimum_required(VERSION 3.16)
project(w02_13f7e580d2 CXX)
set(CMAKE_CXX_STANDARD 17)
set(CMAKE_CXX_STANDARD_REQUIRED ON)
set(CMAKE_CXX_EXTENSIONS OFF)

if(NOT CMAKE_BUILD_TYPE AND NOT CMAKE_CONFIGURATION_TYPES)
    set(CMAKE_BUILD_TYPE Release CACHE STRING "Build type" FORCE)
endif()

# On this macOS image the /usr/bin/ar and /usr/bin/ranlib xcode shims fail
# because no active Xcode is selected, while the standalone Command Line Tools
# toolchain is fully usable. Prefer it when present so archive steps work in
# both the task harness and a plain `cmake -B build` invocation.
if(APPLE AND EXISTS "/Library/Developer/CommandLineTools/usr/bin/ar")
    set(CMAKE_AR "/Library/Developer/CommandLineTools/usr/bin/ar"
        CACHE FILEPATH "Static archive tool" FORCE)
    if(EXISTS "/Library/Developer/CommandLineTools/usr/bin/ranlib")
        set(CMAKE_RANLIB "/Library/Developer/CommandLineTools/usr/bin/ranlib"
            CACHE FILEPATH "Archive index tool" FORCE)
    endif()
endif()

# The library and every consumer must compile cleanly with the mandated
# zero-warning hardening flags.
set(PEAUTH_WARNING_FLAGS -Wall -Wextra -Wconversion -Werror)

add_library(peauth STATIC
    src/sha256.cpp
    src/asn1.cpp
    src/pe_parser.cpp
    src/spc_digest.cpp
    src/authenticode.cpp
)
target_include_directories(peauth PUBLIC
    ${CMAKE_CURRENT_SOURCE_DIR}/include
)
target_compile_options(peauth PRIVATE ${PEAUTH_WARNING_FLAGS})
set_target_properties(peauth PROPERTIES POSITION_INDEPENDENT_CODE ON)

# Command-line verification front-end / embedding example.
add_executable(pe_verify tools/pe_verify.cpp)
target_link_libraries(pe_verify PRIVATE peauth)
target_compile_options(pe_verify PRIVATE ${PEAUTH_WARNING_FLAGS})

# Zero-dependency unit test suite (custom assertion harness, no GoogleTest).
add_executable(peauth_tests tests/test_main.cpp)
target_include_directories(peauth_tests PRIVATE
    ${CMAKE_CURRENT_SOURCE_DIR}/tests
)
target_link_libraries(peauth_tests PRIVATE peauth)
target_compile_options(peauth_tests PRIVATE ${PEAUTH_WARNING_FLAGS})

enable_testing()
add_test(NAME peauth_tests COMMAND peauth_tests)

# Optional independent cross-check against the Node.js crypto reference:
#   node scripts/crosscheck.mjs <fixture-dir> <pe_verify-path>
