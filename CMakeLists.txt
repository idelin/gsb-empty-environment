cmake_minimum_required(VERSION 3.16)

# In some macOS sandbox/CI images /usr/bin/ar is only an xcode-select shim.
# Prefer the standalone Command Line Tools archiver when it is present.
if(APPLE AND NOT CMAKE_AR AND EXISTS
   "/Library/Developer/CommandLineTools/usr/bin/ar")
    set(CMAKE_AR
        "/Library/Developer/CommandLineTools/usr/bin/ar"
        CACHE FILEPATH "Static archive tool")
endif()
if(APPLE AND NOT CMAKE_RANLIB AND EXISTS
   "/Library/Developer/CommandLineTools/usr/bin/ranlib")
    set(CMAKE_RANLIB
        "/Library/Developer/CommandLineTools/usr/bin/ranlib"
        CACHE FILEPATH "Archive index tool")
endif()

project(mle_guard CXX)

set(CMAKE_CXX_STANDARD 17)
set(CMAKE_CXX_STANDARD_REQUIRED ON)
set(CMAKE_CXX_EXTENSIONS OFF)
set(CMAKE_EXPORT_COMPILE_COMMANDS ON)

if(NOT CMAKE_BUILD_TYPE AND NOT CMAKE_CONFIGURATION_TYPES)
    set(CMAKE_BUILD_TYPE Release CACHE STRING "Build type" FORCE)
endif()

add_library(mle_guard src/mle_guard.cpp)
target_include_directories(mle_guard PUBLIC
    "${CMAKE_CURRENT_SOURCE_DIR}/include")
if(CMAKE_CXX_COMPILER_ID MATCHES "Clang|GNU")
    target_compile_options(mle_guard PRIVATE -Wall -Wextra -Wpedantic)
endif()

enable_testing()
add_executable(mle_guard_tests tests/test_mle_guard.cpp)
target_link_libraries(mle_guard_tests PRIVATE mle_guard)
if(CMAKE_CXX_COMPILER_ID MATCHES "Clang|GNU")
    target_compile_options(mle_guard_tests PRIVATE -Wall -Wextra -Wpedantic)
endif()
add_test(NAME mle_guard_tests COMMAND mle_guard_tests)
