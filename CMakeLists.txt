cmake_minimum_required(VERSION 3.16)

if(APPLE AND NOT DEFINED CMAKE_AR AND EXISTS
   "/Library/Developer/CommandLineTools/usr/bin/ar")
    set(CMAKE_AR "/Library/Developer/CommandLineTools/usr/bin/ar"
        CACHE FILEPATH "Static library archiver" FORCE)
    set(CMAKE_RANLIB "/Library/Developer/CommandLineTools/usr/bin/ranlib"
        CACHE FILEPATH "Static library ranlib" FORCE)
endif()

project(w04_8989db4896 CXX)
set(CMAKE_CXX_STANDARD 17)
set(CMAKE_CXX_STANDARD_REQUIRED ON)
set(CMAKE_CXX_EXTENSIONS OFF)

if(NOT CMAKE_BUILD_TYPE AND NOT CMAKE_CONFIGURATION_TYPES)
    set(CMAKE_BUILD_TYPE Debug CACHE STRING "Build type" FORCE)
endif()

add_library(bitlocker_core STATIC
    src/bitlocker.cpp
    src/datum.cpp
    src/consensus.cpp
    src/unlock.cpp
)

target_include_directories(bitlocker_core PUBLIC
    ${CMAKE_CURRENT_SOURCE_DIR}/include
)

target_compile_options(bitlocker_core PRIVATE
    -Wall
    -Wextra
    -Wpedantic
)

include(CTest)

if(BUILD_TESTING)
    add_executable(bitlocker_tests
        tests/test_bitlocker.cpp
    )

    target_link_libraries(bitlocker_tests PRIVATE bitlocker_core)
    target_include_directories(bitlocker_tests PRIVATE
        ${CMAKE_CURRENT_SOURCE_DIR}/tests
    )
    target_compile_options(bitlocker_tests PRIVATE
        -Wall
        -Wextra
        -Wpedantic
    )

    add_test(NAME bitlocker_tests COMMAND bitlocker_tests)
endif()
