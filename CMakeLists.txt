cmake_minimum_required(VERSION 3.16)
project(bissca LANGUAGES CXX)

set(CMAKE_CXX_STANDARD 17)
set(CMAKE_CXX_STANDARD_REQUIRED ON)
set(CMAKE_CXX_EXTENSIONS OFF)

# Some sandbox/CI images ship the Command Line Tools at /Library/Developer/
# CommandLineTools but leave /usr/bin/ar as an xcode-select shim that fails when
# no active developer directory is configured. Prefer the real archiver.
if(APPLE AND EXISTS "/Library/Developer/CommandLineTools/usr/bin/ar")
    set(CMAKE_AR "/Library/Developer/CommandLineTools/usr/bin/ar" CACHE FILEPATH "Static archiver" FORCE)
    set(CMAKE_RANLIB "/Library/Developer/CommandLineTools/usr/bin/ranlib" CACHE FILEPATH "Ranlib" FORCE)
endif()

if(NOT CMAKE_BUILD_TYPE AND NOT CMAKE_CONFIGURATION_TYPES)
    set(CMAKE_BUILD_TYPE Release CACHE STRING "Build type" FORCE)
endif()

option(BISSCA_BUILD_TESTS "Build BISS-CA unit tests" ON)
option(BISSCA_BUILD_EXAMPLES "Build BISS-CA examples" ON)

add_library(bissca STATIC
    src/common.cpp
    src/sha256.cpp
    src/hmac.cpp
    src/aes128.cpp
    src/bigint.cpp
    src/rsa_oaep.cpp
    src/ts_packet.cpp
    src/biss_messages.cpp
    src/ca_host.cpp
)

target_include_directories(bissca PUBLIC
    $<BUILD_INTERFACE:${CMAKE_CURRENT_SOURCE_DIR}/include>
)

if(CMAKE_CXX_COMPILER_ID MATCHES "Clang|GNU")
    target_compile_options(bissca PRIVATE -Wall -Wextra -Wpedantic)
endif()

set_target_properties(bissca PROPERTIES
    POSITION_INDEPENDENT_CODE ON
    CXX_STANDARD 17
    CXX_STANDARD_REQUIRED ON
)

enable_testing()

if(BISSCA_BUILD_TESTS)
    add_subdirectory(tests)
endif()

if(BISSCA_BUILD_EXAMPLES)
    add_executable(bissca_quickstart examples/quickstart.cpp)
    target_link_libraries(bissca_quickstart PRIVATE bissca)
    if(CMAKE_CXX_COMPILER_ID MATCHES "Clang|GNU")
        target_compile_options(bissca_quickstart PRIVATE -Wall -Wextra)
    endif()
    add_test(NAME bissca_quickstart COMMAND bissca_quickstart)
endif()
