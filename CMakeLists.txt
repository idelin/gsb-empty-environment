cmake_minimum_required(VERSION 3.16)
project(w05_a4df51d842 CXX)
set(CMAKE_CXX_STANDARD 17)
set(CMAKE_CXX_STANDARD_REQUIRED ON)
set(CMAKE_EXPORT_COMPILE_COMMANDS ON)

# Some macOS command-line environments expose clang through a wrapper directory
# while /usr/bin/ar is an xcode-select shim. Prefer the archiver next to the
# resolved C++ compiler when it exists.
get_filename_component(EAP_NOOB_CXX_REAL "${CMAKE_CXX_COMPILER}" REALPATH)
get_filename_component(EAP_NOOB_TOOL_DIR "${EAP_NOOB_CXX_REAL}" DIRECTORY)
if(EXISTS "${EAP_NOOB_TOOL_DIR}/ar")
    set(CMAKE_AR "${EAP_NOOB_TOOL_DIR}/ar" CACHE FILEPATH "Static archiver" FORCE)
endif()
if(EXISTS "${EAP_NOOB_TOOL_DIR}/ranlib")
    set(CMAKE_RANLIB "${EAP_NOOB_TOOL_DIR}/ranlib" CACHE FILEPATH "Static library indexer" FORCE)
endif()

if(NOT CMAKE_BUILD_TYPE AND NOT CMAKE_CONFIGURATION_TYPES)
    set(CMAKE_BUILD_TYPE Debug CACHE STRING "Build type" FORCE)
endif()

add_library(eap_noob STATIC
    src/json_codec.cpp
    src/crypto.cpp
    src/eap_noob.cpp
)
target_include_directories(eap_noob PUBLIC
    ${CMAKE_CURRENT_SOURCE_DIR}/include
)
target_compile_features(eap_noob PUBLIC cxx_std_17)
if(CMAKE_CXX_COMPILER_ID MATCHES "Clang|GNU")
    target_compile_options(eap_noob PRIVATE -Wall -Wextra -Wpedantic)
endif()

add_executable(eap_noob_tests tests/test_eap_noob.cpp)
target_link_libraries(eap_noob_tests PRIVATE eap_noob)
if(CMAKE_CXX_COMPILER_ID MATCHES "Clang|GNU")
    target_compile_options(eap_noob_tests PRIVATE -Wall -Wextra -Wpedantic)
endif()

enable_testing()
add_test(NAME eap_noob_unit_tests COMMAND eap_noob_tests)
