cmake_minimum_required(VERSION 3.16)

# Some macOS environments (e.g. headless sandboxes with Command Line Tools
# installed but no active xcode-select developer directory) expose
# /usr/bin/ar and /usr/bin/ranlib as failing xcode-select shims. Point CMake
# at the real CLT binaries in that case; on a normal toolchain the detected
# archiver is left untouched.
if(APPLE)
    set(_nvme_guard_clt_bin "/Library/Developer/CommandLineTools/usr/bin")
    if(EXISTS "${_nvme_guard_clt_bin}/ar")
        if(NOT CMAKE_AR OR CMAKE_AR MATCHES "^/usr/bin/ar$")
            set(CMAKE_AR "${_nvme_guard_clt_bin}/ar" CACHE FILEPATH
                "Static archive archiver" FORCE)
        endif()
        if(EXISTS "${_nvme_guard_clt_bin}/ranlib" AND
           (NOT CMAKE_RANLIB OR CMAKE_RANLIB MATCHES "^/usr/bin/ranlib$"))
            set(CMAKE_RANLIB "${_nvme_guard_clt_bin}/ranlib" CACHE FILEPATH
                "Static library ranlib" FORCE)
        endif()
    endif()
endif()

project(w02_3a5d36165a CXX)
set(CMAKE_CXX_STANDARD 17)
set(CMAKE_CXX_STANDARD_REQUIRED ON)
set(CMAKE_CXX_EXTENSIONS OFF)

if(NOT CMAKE_BUILD_TYPE AND NOT CMAKE_CONFIGURATION_TYPES)
    set(CMAKE_BUILD_TYPE Debug CACHE STRING "Build type" FORCE)
endif()

# Prescribed strict verification flags for every translation unit.
add_library(nvme_guard STATIC
    src/nvme_guard.cpp
)
target_include_directories(nvme_guard PUBLIC
    ${CMAKE_CURRENT_SOURCE_DIR}/include
)
target_compile_options(nvme_guard PRIVATE
    -std=c++17
    -Wall
    -Wextra
    -Wconversion
    -Werror
)

enable_testing()

add_executable(nvme_guard_tests
    tests/test_nvme_guard.cpp
)
target_link_libraries(nvme_guard_tests PRIVATE nvme_guard)
target_compile_options(nvme_guard_tests PRIVATE
    -std=c++17
    -Wall
    -Wextra
    -Wconversion
    -Werror
)

add_test(NAME nvme_guard_unit COMMAND nvme_guard_tests)

# Convenience target: build and run the suite.
add_custom_target(check
    COMMAND ${CMAKE_CTEST_COMMAND} --output-on-failure
    DEPENDS nvme_guard_tests
    USES_TERMINAL
)
