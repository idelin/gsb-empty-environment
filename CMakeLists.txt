cmake_minimum_required(VERSION 3.16)
project(felica_auth CXX)

set(CMAKE_CXX_STANDARD 17)
set(CMAKE_CXX_STANDARD_REQUIRED ON)
set(CMAKE_CXX_EXTENSIONS OFF)

add_library(felica_auth
    src/types.cpp
    src/aes.cpp
    src/cmac.cpp
    src/codec.cpp
    src/protocol.cpp
    src/reader.cpp
    src/card.cpp
)

target_include_directories(felica_auth
    PUBLIC
        ${CMAKE_CURRENT_SOURCE_DIR}/include
    PRIVATE
        ${CMAKE_CURRENT_SOURCE_DIR}/src
)

if(MSVC)
    target_compile_options(felica_auth PRIVATE /W4)
else()
    target_compile_options(felica_auth PRIVATE -Wall -Wextra -Wpedantic)
endif()

enable_testing()

add_executable(felica_tests tests/test_main.cpp)
target_link_libraries(felica_tests PRIVATE felica_auth)

if(MSVC)
    target_compile_options(felica_tests PRIVATE /W4)
else()
    target_compile_options(felica_tests PRIVATE -Wall -Wextra -Wpedantic)
endif()

add_test(NAME felica_auth_tests COMMAND felica_tests)
