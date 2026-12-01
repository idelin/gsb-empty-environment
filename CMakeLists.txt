cmake_minimum_required(VERSION 3.16)

# Some minimal macOS sandboxes expose /usr/bin/ar as an xcode-select shim even when
# the Command Line Tools archive tool is present. Prefer the direct CLT binary when
# the default toolchain metadata cannot resolve an active developer directory.
if(APPLE)
    if((NOT DEFINED CMAKE_AR) OR CMAKE_AR STREQUAL "")
        if(EXISTS "/Library/Developer/CommandLineTools/usr/bin/ar")
            set(CMAKE_AR "/Library/Developer/CommandLineTools/usr/bin/ar"
                CACHE FILEPATH "Static archive tool" FORCE)
        endif()
    endif()
    if((NOT DEFINED CMAKE_RANLIB) OR CMAKE_RANLIB STREQUAL "")
        if(EXISTS "/Library/Developer/CommandLineTools/usr/bin/ranlib")
            set(CMAKE_RANLIB "/Library/Developer/CommandLineTools/usr/bin/ranlib"
                CACHE FILEPATH "Static archive index tool" FORCE)
        endif()
    endif()
endif()

project(w02_feae95a935 CXX)
set(CMAKE_CXX_STANDARD 17)
set(CMAKE_CXX_STANDARD_REQUIRED ON)
set(CMAKE_CXX_EXTENSIONS OFF)

add_library(gsb_boot_guard STATIC
    src/sha256.cpp
    src/boot_guard.cpp
)

target_include_directories(gsb_boot_guard PUBLIC
    ${CMAKE_CURRENT_SOURCE_DIR}/include
)

target_compile_options(gsb_boot_guard PRIVATE
    -std=c++17
    -Wall
    -Wextra
    -Wconversion
    -Werror
)

enable_testing()

add_executable(gsb_boot_guard_tests
    tests/test_boot_guard.cpp
)

target_link_libraries(gsb_boot_guard_tests PRIVATE gsb_boot_guard)

target_compile_options(gsb_boot_guard_tests PRIVATE
    -std=c++17
    -Wall
    -Wextra
    -Wconversion
    -Werror
)

add_test(NAME gsb_boot_guard_tests COMMAND gsb_boot_guard_tests)
