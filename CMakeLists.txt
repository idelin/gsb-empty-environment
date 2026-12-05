cmake_minimum_required(VERSION 3.16)
project(zstd_audit LANGUAGES CXX)

# In minimal Command Line Tools environments the /usr/bin/ar and
# /usr/bin/ranlib entries are xcrun shims that can fail when xcrun is not
# installed next to the active developer dir. Prefer the real tools shipped
# with the Command Line Tools in that case.
if(APPLE)
    find_program(ZA_CLANG_AR NAMES ar
                 HINTS /Library/Developer/CommandLineTools/usr/bin
                 NO_DEFAULT_PATH)
    if(ZA_CLANG_AR AND (CMAKE_AR MATCHES "/usr/bin/ar" OR NOT CMAKE_AR))
        set(CMAKE_AR "${ZA_CLANG_AR}" CACHE FILEPATH "Static archive tool" FORCE)
        if(EXISTS /Library/Developer/CommandLineTools/usr/bin/ranlib)
            set(CMAKE_RANLIB /Library/Developer/CommandLineTools/usr/bin/ranlib
                CACHE FILEPATH "Static archive symbol indexer" FORCE)
        endif()
    endif()
endif()

set(CMAKE_CXX_STANDARD 17)
set(CMAKE_CXX_STANDARD_REQUIRED ON)
set(CMAKE_CXX_EXTENSIONS OFF)

if(NOT CMAKE_BUILD_TYPE AND NOT CMAKE_CONFIGURATION_TYPES)
    set(CMAKE_BUILD_TYPE Release CACHE STRING "Build type" FORCE)
endif()

# Pure C++17 static detection library (no external dependencies).
add_library(zstd_audit STATIC
    src/audit.cpp
    src/block_audit.cpp
    src/fse_audit.cpp
    src/huffman_audit.cpp
)
target_include_directories(zstd_audit PUBLIC
    ${CMAKE_CURRENT_SOURCE_DIR}/include
)
target_compile_options(zstd_audit PRIVATE
    -Wall -Wextra -Wpedantic -Wno-unused-parameter
)

# Command-line front-end used by the boundary agent / manual verification.
add_executable(zstd-audit-cli app/zstd_audit_cli.cpp)
target_link_libraries(zstd-audit-cli PRIVATE zstd_audit)
target_compile_options(zstd-audit-cli PRIVATE
    -Wall -Wextra -Wpedantic
)

# Dual-class sample unit tests: real reference-zstd benign frames plus
# hand-crafted malicious/attack frames. Generated fixtures are checked in
# (tests/generated_fixtures.hpp, tests/test_vectors.hpp); Node is only needed
# to regenerate them via tools/gen_fixtures.mjs / tools/gen_test_vectors.mjs.
enable_testing()

add_executable(zstd_audit_tests
    tests/test_main.cpp
    tests/test_benign.cpp
    tests/test_malicious.cpp
)
target_include_directories(zstd_audit_tests PRIVATE
    ${CMAKE_CURRENT_SOURCE_DIR}/tests
)
target_link_libraries(zstd_audit_tests PRIVATE zstd_audit)
target_compile_options(zstd_audit_tests PRIVATE
    -Wall -Wextra -Wpedantic -Wno-unused-parameter
)
target_compile_definitions(zstd_audit_tests PRIVATE
    ZA_TEST_SOURCE_DIR="${CMAKE_CURRENT_SOURCE_DIR}"
)

add_test(NAME zstd_audit_unit COMMAND zstd_audit_tests)
