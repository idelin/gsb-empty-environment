cmake_minimum_required(VERSION 3.16)
project(m68040_mmu LANGUAGES CXX)

set(CMAKE_CXX_STANDARD 17)
set(CMAKE_CXX_STANDARD_REQUIRED ON)
set(CMAKE_CXX_EXTENSIONS OFF)

add_library(m68040_mmu
    src/m68040_mmu.cpp
)
target_include_directories(m68040_mmu
    PUBLIC
        ${CMAKE_CURRENT_SOURCE_DIR}/include
)
target_compile_features(m68040_mmu PUBLIC cxx_std_17)

if(CMAKE_CXX_COMPILER_ID MATCHES "Clang|GNU")
    target_compile_options(m68040_mmu PRIVATE
        -Wall
        -Wextra
        -Wpedantic
    )
endif()

include(CTest)
if(BUILD_TESTING)
    add_executable(m68040_mmu_tests
        tests/m68040_mmu_tests.cpp
    )
    target_link_libraries(m68040_mmu_tests PRIVATE m68040_mmu)
    target_compile_features(m68040_mmu_tests PRIVATE cxx_std_17)

    if(CMAKE_CXX_COMPILER_ID MATCHES "Clang|GNU")
        target_compile_options(m68040_mmu_tests PRIVATE
            -Wall
            -Wextra
            -Wpedantic
        )
    endif()

    add_test(NAME m68040_mmu_tests COMMAND m68040_mmu_tests)
endif()
