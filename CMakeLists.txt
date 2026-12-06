cmake_minimum_required(VERSION 3.16)
project(av2_security LANGUAGES CXX)

set(CMAKE_CXX_STANDARD 17)
set(CMAKE_CXX_STANDARD_REQUIRED ON)
set(CMAKE_CXX_EXTENSIONS OFF)

add_library(av2
    src/common.cpp
    src/crypto.cpp
    src/set_key.cpp
    src/derivation.cpp
    src/frame.cpp
    src/nonce.cpp
    src/station.cpp
    src/cco.cpp
)

target_include_directories(av2 PUBLIC
    $<BUILD_INTERFACE:${CMAKE_CURRENT_SOURCE_DIR}/include>
)

if(MSVC)
    target_compile_options(av2 PRIVATE /W4)
else()
    target_compile_options(av2 PRIVATE -Wall -Wextra -Wpedantic)
endif()

include(CTest)
if(BUILD_TESTING)
    add_executable(av2_tests tests/test_main.cpp)
    target_link_libraries(av2_tests PRIVATE av2)
    add_test(NAME av2_tests COMMAND av2_tests)
endif()
