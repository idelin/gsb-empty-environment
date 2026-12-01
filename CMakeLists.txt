cmake_minimum_required(VERSION 3.16)
# On some macOS command-line setups /usr/bin/ar is an xcode-select shim that
# fails without Xcode.app. Prefer the working Command Line Tools binaries when
# they exist; harmless on Linux/other platforms.
if(APPLE AND NOT CMAKE_AR)
    if(EXISTS "/Library/Developer/CommandLineTools/usr/bin/ar")
        set(CMAKE_AR "/Library/Developer/CommandLineTools/usr/bin/ar"
            CACHE FILEPATH "Archiver" FORCE)
    endif()
    if(EXISTS "/Library/Developer/CommandLineTools/usr/bin/ranlib")
        set(CMAKE_RANLIB "/Library/Developer/CommandLineTools/usr/bin/ranlib"
            CACHE FILEPATH "Ranlib" FORCE)
    endif()
endif()

project(w02_fc2b14b1cb CXX)

set(CMAKE_CXX_STANDARD 17)
set(CMAKE_CXX_STANDARD_REQUIRED ON)
set(CMAKE_CXX_EXTENSIONS OFF)

# Mandatory strict build flags for every translation unit.
add_compile_options(
    $<$<COMPILE_LANGUAGE:CXX>:-std=c++17>
    $<$<COMPILE_LANGUAGE:CXX>:-Wall>
    $<$<COMPILE_LANGUAGE:CXX>:-Wextra>
    $<$<COMPILE_LANGUAGE:CXX>:-Wconversion>
    $<$<COMPILE_LANGUAGE:CXX>:-Werror>
)

add_library(btrfsguard STATIC
    src/checksums.cpp
    src/image_source.cpp
    src/chunk_map.cpp
    src/tree_walker.cpp
    src/verifier.cpp
    src/report.cpp
    src/c_api.cpp
)
target_include_directories(btrfsguard PUBLIC
    ${CMAKE_CURRENT_SOURCE_DIR}/include
)

add_executable(btrfs-approve tools/btrfs_approve.cpp)
target_link_libraries(btrfs-approve PRIVATE btrfsguard)

add_executable(btrfs-fixture tools/btrfs_fixture.cpp)
target_include_directories(btrfs-fixture PRIVATE
    ${CMAKE_CURRENT_SOURCE_DIR}/src
    ${CMAKE_CURRENT_SOURCE_DIR}/tests
)
target_link_libraries(btrfs-fixture PRIVATE btrfsguard)

add_executable(btrfsguard_tests tests/test_btrfs_guard.cpp)
target_include_directories(btrfsguard_tests PRIVATE
    ${CMAKE_CURRENT_SOURCE_DIR}/src
    ${CMAKE_CURRENT_SOURCE_DIR}/tests
)
target_link_libraries(btrfsguard_tests PRIVATE btrfsguard)

enable_testing()
add_test(NAME unit_tests COMMAND btrfsguard_tests)

# Optional sanitizer build: cmake -B build-asan -DBTRFS_GUARD_ASAN=ON
option(BTRFS_GUARD_ASAN "Build tests with AddressSanitizer+UBSan" OFF)
if(BTRFS_GUARD_ASAN)
    target_compile_options(btrfsguard PRIVATE
        -fsanitize=address,undefined -fno-omit-frame-pointer)
    target_compile_options(btrfsguard_tests PRIVATE
        -fsanitize=address,undefined -fno-omit-frame-pointer)
    target_link_options(btrfsguard PRIVATE -fsanitize=address,undefined)
    target_link_options(btrfsguard_tests PRIVATE -fsanitize=address,undefined)
endif()
