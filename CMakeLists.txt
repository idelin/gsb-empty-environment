cmake_minimum_required(VERSION 3.16)

# In minimal Command Line Tools sandboxes the macOS /usr/bin/ar and
# /usr/bin/ranlib launcher shims can fail with an xcode-select error. Prefer the
# real archiver shipped with the Command Line Tools when present. This only
# affects tool discovery; the library itself is pure C++17.
if(APPLE AND EXISTS "/Library/Developer/CommandLineTools/usr/bin/ar")
    set(CMAKE_AR "/Library/Developer/CommandLineTools/usr/bin/ar"
        CACHE FILEPATH "Archiver for static libraries" FORCE)
endif()
if(APPLE AND EXISTS "/Library/Developer/CommandLineTools/usr/bin/ranlib")
    set(CMAKE_RANLIB "/Library/Developer/CommandLineTools/usr/bin/ranlib"
        CACHE FILEPATH "Static library indexer" FORCE)
endif()

project(w08_e2c194f8e9 CXX)
set(CMAKE_CXX_STANDARD 17)
set(CMAKE_CXX_STANDARD_REQUIRED ON)
set(CMAKE_CXX_EXTENSIONS OFF)

if(NOT CMAKE_BUILD_TYPE AND NOT CMAKE_CONFIGURATION_TYPES)
    set(CMAKE_BUILD_TYPE Release CACHE STRING "Build type" FORCE)
endif()

add_library(advfs STATIC
    src/advfs_scanner.cpp
    src/advfs_json.cpp
)
target_include_directories(advfs PUBLIC
    ${CMAKE_CURRENT_SOURCE_DIR}/include
)
if(CMAKE_CXX_COMPILER_ID MATCHES "Clang|GNU")
    target_compile_options(advfs PRIVATE -Wall -Wextra -Wpedantic)
endif()

add_executable(advfs_tests tests/test_advfs.cpp)
target_link_libraries(advfs_tests PRIVATE advfs)
if(CMAKE_CXX_COMPILER_ID MATCHES "Clang|GNU")
    target_compile_options(advfs_tests PRIVATE -Wall -Wextra -Wpedantic)
endif()

add_executable(advfs_scan tools/advfs_scan.cpp)
target_link_libraries(advfs_scan PRIVATE advfs)
if(CMAKE_CXX_COMPILER_ID MATCHES "Clang|GNU")
    target_compile_options(advfs_scan PRIVATE -Wall -Wextra -Wpedantic)
endif()

add_executable(advfs_mkfixture tests/mkfixture.cpp)
target_link_libraries(advfs_mkfixture PRIVATE advfs)
if(CMAKE_CXX_COMPILER_ID MATCHES "Clang|GNU")
    target_compile_options(advfs_mkfixture PRIVATE -Wall -Wextra -Wpedantic)
endif()

enable_testing()

add_test(NAME unit_tests COMMAND advfs_tests)
set_tests_properties(unit_tests PROPERTIES WORKING_DIRECTORY "${CMAKE_BINARY_DIR}")

add_test(NAME cli_good_clean
    COMMAND /bin/sh -c
        "$<TARGET_FILE:advfs_mkfixture> good ${CMAKE_BINARY_DIR}/advfs_good.img && $<TARGET_FILE:advfs_scan> ${CMAKE_BINARY_DIR}/advfs_good.img --expect-clean")

add_test(NAME cli_bad_headline_codes
    COMMAND /bin/sh -c
        "$<TARGET_FILE:advfs_mkfixture> bad ${CMAKE_BINARY_DIR}/advfs_bad.img && $<TARGET_FILE:advfs_scan> ${CMAKE_BINARY_DIR}/advfs_bad.img --require-code MCELL_CHAIN_CYCLE --require-code BSMRT_RECORD_OVERRUN --require-code SBM_XOR_MISMATCH --require-code SBM_BLOCK_FREE_BUT_REFERENCED --require-code BLOCK_ALIAS")

add_test(NAME cli_alias_fixture
    COMMAND /bin/sh -c
        "$<TARGET_FILE:advfs_mkfixture> alias ${CMAKE_BINARY_DIR}/advfs_alias.img && $<TARGET_FILE:advfs_scan> ${CMAKE_BINARY_DIR}/advfs_alias.img --require-code BLOCK_ALIAS --forbid-code SBM_BLOCK_FREE_BUT_REFERENCED")
