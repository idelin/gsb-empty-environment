cmake_minimum_required(VERSION 3.16)
project(rplsec LANGUAGES CXX)

set(CMAKE_CXX_STANDARD 17)
set(CMAKE_CXX_STANDARD_REQUIRED ON)
set(CMAKE_CXX_EXTENSIONS OFF)

add_library(rplsec STATIC
    src/aes128.cpp
    src/aes128_ccm.cpp
    src/codec.cpp
    src/protocol.cpp
    src/security.cpp
)

target_include_directories(rplsec PUBLIC
    $<BUILD_INTERFACE:${CMAKE_CURRENT_SOURCE_DIR}/include>
    $<INSTALL_INTERFACE:include>
)

if(MSVC)
    target_compile_options(rplsec PRIVATE /W4)
else()
    target_compile_options(rplsec PRIVATE -Wall -Wextra)
endif()

enable_testing()

add_executable(rplsec_tests tests/test_main.cpp)
target_link_libraries(rplsec_tests PRIVATE rplsec)
if(MSVC)
    target_compile_options(rplsec_tests PRIVATE /W4)
else()
    target_compile_options(rplsec_tests PRIVATE -Wall -Wextra)
endif()

add_test(NAME rplsec_tests COMMAND rplsec_tests)
