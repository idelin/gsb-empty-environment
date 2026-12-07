cmake_minimum_required(VERSION 3.16)
project(knx_data_secure CXX)

set(CMAKE_CXX_STANDARD 17)
set(CMAKE_CXX_STANDARD_REQUIRED ON)
set(CMAKE_CXX_EXTENSIONS OFF)

add_library(knxsecure STATIC
    src/aes128.cpp
    src/ccm.cpp
    src/security.cpp
    src/frame.cpp
    src/key_store.cpp
    src/endpoint.cpp
)

target_include_directories(knxsecure PUBLIC
    $<BUILD_INTERFACE:${CMAKE_CURRENT_SOURCE_DIR}/include>
    $<INSTALL_INTERFACE:include>
)

if(CMAKE_CXX_COMPILER_ID MATCHES "Clang|GNU")
    target_compile_options(knxsecure PRIVATE -Wall -Wextra -Wpedantic -Wconversion)
endif()

enable_testing()

add_executable(knxsecure_tests tests/tests.cpp)
target_link_libraries(knxsecure_tests PRIVATE knxsecure)
target_compile_options(knxsecure_tests PRIVATE -Wall -Wextra -Wpedantic)
add_test(NAME knxsecure_tests COMMAND knxsecure_tests)
