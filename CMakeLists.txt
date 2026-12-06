cmake_minimum_required(VERSION 3.16)

# Some macOS command-line environments have an xcode-select shim at
# /usr/bin/ar while the standalone Command Line Tools provide a working ar.
if(APPLE AND EXISTS "/Library/Developer/CommandLineTools/usr/bin/ar")
    set(CMAKE_AR "/Library/Developer/CommandLineTools/usr/bin/ar"
        CACHE FILEPATH "Archiver executable" FORCE)
    set(CMAKE_RANLIB "/Library/Developer/CommandLineTools/usr/bin/ranlib"
        CACHE FILEPATH "Ranlib executable" FORCE)
endif()

project(pic32mz_sba_isolation LANGUAGES CXX)
set(CMAKE_CXX_STANDARD 17)
set(CMAKE_CXX_STANDARD_REQUIRED ON)
set(CMAKE_CXX_EXTENSIONS OFF)

option(PIC32MZ_SBA_BUILD_TESTS "Build PIC32MZ SBA unit tests" ON)

add_library(pic32mz_sba STATIC
    src/sba.cpp
    include/pic32mz/sba.hpp
)

target_include_directories(pic32mz_sba PUBLIC
    ${CMAKE_CURRENT_SOURCE_DIR}/include
)

if(MSVC)
    target_compile_options(pic32mz_sba PRIVATE /W4 /permissive-)
else()
    target_compile_options(pic32mz_sba PRIVATE
        -Wall
        -Wextra
        -Wpedantic
        -Wshadow
    )
endif()

if(PIC32MZ_SBA_BUILD_TESTS)
    enable_testing()

    add_executable(sba_unit_tests tests/test_sba.cpp)
    target_link_libraries(sba_unit_tests PRIVATE pic32mz_sba)

    if(MSVC)
        target_compile_options(sba_unit_tests PRIVATE /W4 /permissive-)
    else()
        target_compile_options(sba_unit_tests PRIVATE
            -Wall
            -Wextra
            -Wpedantic
            -Wshadow
        )
    endif()

    add_test(NAME pic32mz_sba_unit_tests
             COMMAND sba_unit_tests)
endif()
