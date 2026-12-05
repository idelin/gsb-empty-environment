cmake_minimum_required(VERSION 3.16)
project(nsh_guard CXX)
set(CMAKE_CXX_STANDARD 17)
set(CMAKE_CXX_STANDARD_REQUIRED ON)
set(CMAKE_CXX_EXTENSIONS OFF)

find_program(NSH_REAL_AR NAMES ar
    HINTS /Library/Developer/CommandLineTools/usr/bin)
if(NSH_REAL_AR)
    set(CMAKE_AR "${NSH_REAL_AR}" CACHE FILEPATH "Static library archiver" FORCE)
endif()

find_program(NSH_REAL_RANLIB NAMES ranlib
    HINTS /Library/Developer/CommandLineTools/usr/bin)
if(NSH_REAL_RANLIB)
    set(CMAKE_RANLIB "${NSH_REAL_RANLIB}" CACHE FILEPATH "Static library indexer" FORCE)
endif()

if(NOT CMAKE_BUILD_TYPE AND NOT CMAKE_CONFIGURATION_TYPES)
    set(CMAKE_BUILD_TYPE Release CACHE STRING "Build type" FORCE)
endif()

add_library(nsh_guard STATIC
    src/status.cpp
    src/sha256.cpp
    src/hmac.cpp
    src/nsh_codec.cpp
    src/rfc9145.cpp
    src/policy.cpp
)

target_include_directories(nsh_guard PUBLIC
    "${CMAKE_CURRENT_SOURCE_DIR}/include"
)

if(CMAKE_CXX_COMPILER_ID MATCHES "Clang|GNU")
    target_compile_options(nsh_guard PRIVATE -Wall -Wextra -Wpedantic)
endif()

enable_testing()

add_executable(nsh_guard_tests
    tests/test_nsh_guard.cpp
)

target_link_libraries(nsh_guard_tests PRIVATE nsh_guard)

if(CMAKE_CXX_COMPILER_ID MATCHES "Clang|GNU")
    target_compile_options(nsh_guard_tests PRIVATE -Wall -Wextra -Wpedantic)
endif()

add_test(NAME nsh_guard_tests COMMAND nsh_guard_tests)
