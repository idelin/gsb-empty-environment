cmake_minimum_required(VERSION 3.16)

if(APPLE AND EXISTS "/Library/Developer/CommandLineTools/usr/bin/ar")
    set(CMAKE_AR "/Library/Developer/CommandLineTools/usr/bin/ar"
        CACHE FILEPATH "Archiver executable" FORCE)
    if(EXISTS "/Library/Developer/CommandLineTools/usr/bin/ranlib")
        set(CMAKE_RANLIB "/Library/Developer/CommandLineTools/usr/bin/ranlib"
            CACHE FILEPATH "Ranlib executable" FORCE)
    endif()
endif()

project(pfcp_verify LANGUAGES CXX)

set(CMAKE_CXX_STANDARD 17)
set(CMAKE_CXX_STANDARD_REQUIRED ON)
set(CMAKE_CXX_EXTENSIONS OFF)

set(PFCP_STRICT_WARNINGS
    -Wall
    -Wextra
    -Wconversion
    -Werror
)

add_library(pfcp_verify STATIC
    src/pfcp_verify.cpp
)

target_include_directories(pfcp_verify PUBLIC
    ${CMAKE_CURRENT_SOURCE_DIR}/include
)

target_compile_options(pfcp_verify PRIVATE ${PFCP_STRICT_WARNINGS})

add_executable(pfcp_tests
    tests/test_pfcp.cpp
)

target_link_libraries(pfcp_tests PRIVATE pfcp_verify)
target_compile_options(pfcp_tests PRIVATE ${PFCP_STRICT_WARNINGS})

enable_testing()
add_test(NAME pfcp_offline_unit_tests COMMAND pfcp_tests)
