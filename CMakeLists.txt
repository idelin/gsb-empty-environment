cmake_minimum_required(VERSION 3.16)
project(w06_b69574321c CXX)
set(CMAKE_CXX_STANDARD 17)
set(CMAKE_CXX_STANDARD_REQUIRED ON)
set(CMAKE_CXX_EXTENSIONS OFF)

if(NOT CMAKE_BUILD_TYPE AND NOT CMAKE_CONFIGURATION_TYPES)
    set(CMAKE_BUILD_TYPE Release CACHE STRING "Build type" FORCE)
endif()

add_library(cansec STATIC
    src/cansec.cpp
    src/aes_gcm.cpp
)
target_include_directories(cansec PUBLIC
    $<BUILD_INTERFACE:${CMAKE_CURRENT_SOURCE_DIR}/include>
)
target_compile_options(cansec PRIVATE -Wall -Wextra -Wpedantic)

add_executable(test_cansec tests/test_cansec.cpp)
target_link_libraries(test_cansec PRIVATE cansec)
target_compile_options(test_cansec PRIVATE -Wall -Wextra -Wpedantic)

enable_testing()
add_test(NAME cansec_self_tests COMMAND test_cansec)

add_executable(test_cansec_san tests/test_cansec.cpp)
target_link_libraries(test_cansec_san PRIVATE cansec)
target_compile_options(test_cansec_san PRIVATE -Wall -Wextra -Wpedantic
    -fsanitize=address,undefined -fno-omit-frame-pointer)
target_link_options(test_cansec_san PRIVATE -fsanitize=address,undefined)

add_executable(cansec_demo examples/gateway_demo.cpp)
target_link_libraries(cansec_demo PRIVATE cansec)
target_compile_options(cansec_demo PRIVATE -Wall -Wextra -Wpedantic)
