cmake_minimum_required(VERSION 3.16)
project(w06_602290094e CXX)
set(CMAKE_CXX_STANDARD 17)
set(CMAKE_CXX_STANDARD_REQUIRED ON)
set(CMAKE_CXX_EXTENSIONS OFF)

option(SPU_BUILD_TESTS "Build the self-contained SPU unit tests" ON)

add_library(spu_core OBJECT
    src/spu.cpp
)
target_include_directories(spu_core PUBLIC
    ${CMAKE_CURRENT_SOURCE_DIR}/include
)
target_compile_options(spu_core PRIVATE
    -Wall
    -Wextra
    -Wpedantic
)

if(SPU_BUILD_TESTS)
    enable_testing()

    add_executable(test_spu
        tests/test_spu.cpp
    )
    target_link_libraries(test_spu PRIVATE spu_core)
    target_compile_options(test_spu PRIVATE
        -Wall
        -Wextra
        -Wpedantic
    )

    add_test(NAME spu_unit_tests COMMAND test_spu)
endif()
