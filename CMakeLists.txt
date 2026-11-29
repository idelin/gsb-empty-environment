cmake_minimum_required(VERSION 3.16)

project(conntrack_gateway LANGUAGES CXX)

set(CMAKE_CXX_STANDARD 17)
set(CMAKE_CXX_STANDARD_REQUIRED ON)
set(CMAKE_CXX_EXTENSIONS OFF)

add_library(conntrack STATIC
    src/conntrack.cpp
)

add_library(conntrack::conntrack ALIAS conntrack)

target_include_directories(conntrack
    PUBLIC
        ${CMAKE_CURRENT_SOURCE_DIR}/include
)

target_compile_features(conntrack PUBLIC cxx_std_17)

target_compile_options(conntrack
    PRIVATE
        -Wall
        -Wextra
        -Wconversion
        -Werror
)

option(CONNTRACK_BUILD_TESTS "Build the conntrack unit tests" ON)

if(CONNTRACK_BUILD_TESTS)
    enable_testing()

    add_executable(conntrack_tests
        tests/test_conntrack.cpp
    )

    target_link_libraries(conntrack_tests PRIVATE conntrack)
    target_compile_options(conntrack_tests
        PRIVATE
            -Wall
            -Wextra
            -Wconversion
            -Werror
    )

    add_test(NAME conntrack_tests COMMAND conntrack_tests)
endif()
