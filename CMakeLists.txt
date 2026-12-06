cmake_minimum_required(VERSION 3.16)

if(APPLE AND EXISTS "/Library/Developer/CommandLineTools/usr/bin/ar")
    set(CMAKE_AR "/Library/Developer/CommandLineTools/usr/bin/ar" CACHE FILEPATH "Archive tool" FORCE)
endif()
if(APPLE AND EXISTS "/Library/Developer/CommandLineTools/usr/bin/ranlib")
    set(CMAKE_RANLIB "/Library/Developer/CommandLineTools/usr/bin/ranlib" CACHE FILEPATH "Ranlib tool" FORCE)
endif()

project(sh4_mmu_sq_engine CXX)
set(CMAKE_CXX_STANDARD 17)
set(CMAKE_CXX_STANDARD_REQUIRED ON)
set(CMAKE_CXX_EXTENSIONS OFF)

if(NOT CMAKE_BUILD_TYPE AND NOT CMAKE_CONFIGURATION_TYPES)
    set(CMAKE_BUILD_TYPE Release CACHE STRING "Build type" FORCE)
endif()

add_library(sh4_mmu STATIC
    src/mmu_engine.cpp
)
target_include_directories(sh4_mmu PUBLIC
    ${CMAKE_CURRENT_SOURCE_DIR}/include
)
target_compile_options(sh4_mmu PRIVATE -Wall -Wextra -Wpedantic)

enable_testing()

add_executable(sh4_mmu_tests
    tests/test_mmu_engine.cpp
)
target_link_libraries(sh4_mmu_tests PRIVATE sh4_mmu)
target_compile_options(sh4_mmu_tests PRIVATE -Wall -Wextra -Wpedantic)

add_test(NAME sh4_mmu_unit_tests COMMAND sh4_mmu_tests)
