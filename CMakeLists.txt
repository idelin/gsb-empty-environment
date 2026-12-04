cmake_minimum_required(VERSION 3.16)
project(w05_a0ef70853b CXX)
set(CMAKE_CXX_STANDARD 17)
set(CMAKE_CXX_STANDARD_REQUIRED ON)
set(CMAKE_CXX_EXTENSIONS OFF)

if(APPLE AND EXISTS "/Library/Developer/CommandLineTools/usr/bin/ar" AND
   (NOT CMAKE_AR OR CMAKE_AR STREQUAL "ar" OR
    CMAKE_AR STREQUAL "/usr/bin/ar"))
    set(CMAKE_AR "/Library/Developer/CommandLineTools/usr/bin/ar"
        CACHE FILEPATH "Archiver executable" FORCE)
endif()

if(APPLE AND EXISTS "/Library/Developer/CommandLineTools/usr/bin/ranlib" AND
   (NOT CMAKE_RANLIB OR CMAKE_RANLIB STREQUAL "ranlib" OR
    CMAKE_RANLIB STREQUAL "/usr/bin/ranlib"))
    set(CMAKE_RANLIB "/Library/Developer/CommandLineTools/usr/bin/ranlib"
        CACHE FILEPATH "Ranlib executable" FORCE)
endif()

option(PEF_BUILD_TESTS "Build PEF page ownership unit tests" ON)

add_library(pef_page_ownership
    src/page_ownership_monitor.cpp
)
target_include_directories(pef_page_ownership PUBLIC
    ${CMAKE_CURRENT_SOURCE_DIR}/include
)
target_compile_options(pef_page_ownership PRIVATE
    -Wall
    -Wextra
    -Wpedantic
)

if(PEF_BUILD_TESTS)
    enable_testing()

    add_executable(pef_page_ownership_tests
        tests/test_page_ownership.cpp
    )
    target_link_libraries(pef_page_ownership_tests PRIVATE
        pef_page_ownership
    )
    target_compile_options(pef_page_ownership_tests PRIVATE
        -Wall
        -Wextra
        -Wpedantic
    )

    add_test(
        NAME pef_page_ownership_tests
        COMMAND pef_page_ownership_tests
    )
endif()
