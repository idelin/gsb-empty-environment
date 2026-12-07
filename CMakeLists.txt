cmake_minimum_required(VERSION 3.16)

if(APPLE AND EXISTS "/Library/Developer/CommandLineTools/usr/bin/ar")
    set(CMAKE_AR "/Library/Developer/CommandLineTools/usr/bin/ar" CACHE FILEPATH "Archiver" FORCE)
    set(CMAKE_RANLIB "/Library/Developer/CommandLineTools/usr/bin/ranlib" CACHE FILEPATH "Ranlib" FORCE)
endif()

project(w08_2003c9a545 CXX)
set(CMAKE_CXX_STANDARD 17)
set(CMAKE_CXX_STANDARD_REQUIRED ON)
set(CMAKE_CXX_EXTENSIONS OFF)

option(GSB_BOOKE_BUILD_TESTS "Build the Book-E MMU unit tests" ON)

add_library(booke_mmu STATIC
    src/booke_mmu.cpp
)
target_include_directories(booke_mmu PUBLIC
    ${CMAKE_CURRENT_SOURCE_DIR}/include
)
target_compile_options(booke_mmu PRIVATE
    $<$<CXX_COMPILER_ID:Clang,GNU>:-Wall -Wextra -Wpedantic>
)

if(GSB_BOOKE_BUILD_TESTS)
    enable_testing()

    add_executable(booke_mmu_tests
        tests/test_booke_mmu.cpp
    )
    target_link_libraries(booke_mmu_tests PRIVATE booke_mmu)
    target_compile_options(booke_mmu_tests PRIVATE
        $<$<CXX_COMPILER_ID:Clang,GNU>:-Wall -Wextra -Wpedantic>
    )

    add_test(NAME booke_mmu_unit_tests
             COMMAND booke_mmu_tests)
endif()
