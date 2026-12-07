cmake_minimum_required(VERSION 3.16)
# In restricted sandboxes the /usr/bin/ar shim can fail with an xcode-select
# error; prefer the archiver shipped with the active Command Line Tools.
find_program(CBKE_REAL_AR NAMES ar
    PATHS /Library/Developer/CommandLineTools/usr/bin
    NO_DEFAULT_PATH)
if(CBKE_REAL_AR)
    set(CMAKE_AR "${CBKE_REAL_AR}" CACHE FILEPATH "Static archiver" FORCE)
endif()
find_program(CBKE_REAL_RANLIB NAMES ranlib
    PATHS /Library/Developer/CommandLineTools/usr/bin
    NO_DEFAULT_PATH)
if(CBKE_REAL_RANLIB)
    set(CMAKE_RANLIB "${CBKE_REAL_RANLIB}" CACHE FILEPATH "Archive indexer" FORCE)
endif()

project(w08_d7f6648209 CXX)
set(CMAKE_CXX_STANDARD 17)
set(CMAKE_CXX_STANDARD_REQUIRED ON)

if(NOT CMAKE_BUILD_TYPE AND NOT CMAKE_CONFIGURATION_TYPES)
    set(CMAKE_BUILD_TYPE Release CACHE STRING "Build type" FORCE)
endif()

add_library(cbke STATIC
    src/common.cpp
    src/sha256.cpp
    src/hmac_sha256.cpp
    src/rng.cpp
    src/p256.cpp
    src/ecqv.cpp
    src/ecmqv.cpp
    src/session.cpp
)
target_include_directories(cbke PUBLIC
    $<BUILD_INTERFACE:${CMAKE_CURRENT_SOURCE_DIR}/include>
)
target_compile_options(cbke PRIVATE -Wall -Wextra -Wpedantic -Wno-unused-parameter)

enable_testing()

add_executable(cbke_tests tests/test_cbke.cpp)
target_link_libraries(cbke_tests PRIVATE cbke)
target_compile_options(cbke_tests PRIVATE -Wall -Wextra -Wpedantic)
add_test(NAME cbke_unit_tests COMMAND cbke_tests)

add_executable(cbke_demo examples/handshake_demo.cpp)
target_link_libraries(cbke_demo PRIVATE cbke)
target_compile_options(cbke_demo PRIVATE -Wall -Wextra -Wpedantic)
