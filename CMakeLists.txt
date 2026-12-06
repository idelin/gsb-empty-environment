cmake_minimum_required(VERSION 3.16)
project(w07_8e9653db2c CXX)

set(CMAKE_CXX_STANDARD 17)
set(CMAKE_CXX_STANDARD_REQUIRED ON)
set(CMAKE_CXX_EXTENSIONS OFF)

if(NOT CMAKE_BUILD_TYPE AND NOT CMAKE_CONFIGURATION_TYPES)
    set(CMAKE_BUILD_TYPE Release CACHE STRING "Build type" FORCE)
endif()

add_library(ntag424_auth STATIC
    src/aes128.cpp
    src/cmac.cpp
    src/sdm.cpp
    src/state_machine.cpp
)

target_include_directories(ntag424_auth PUBLIC
    ${CMAKE_CURRENT_SOURCE_DIR}/include
)

if(CMAKE_CXX_COMPILER_ID MATCHES "GNU|Clang|AppleClang")
    target_compile_options(ntag424_auth PRIVATE
        -Wall
        -Wextra
        -Wpedantic
        -Werror
    )
endif()

enable_testing()

add_executable(ntag424_tests tests/test_ntag424.cpp)
target_link_libraries(ntag424_tests PRIVATE ntag424_auth)
target_compile_options(ntag424_tests PRIVATE -Wall -Wextra -Wpedantic)
add_test(NAME ntag424_state_machine COMMAND ntag424_tests)

add_executable(ntag424_gateway_demo examples/gateway_demo.cpp)
target_link_libraries(ntag424_gateway_demo PRIVATE ntag424_auth)
target_compile_options(ntag424_gateway_demo PRIVATE
    -Wall
    -Wextra
    -Wpedantic
    -Werror
)
