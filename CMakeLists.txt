cmake_minimum_required(VERSION 3.16)
project(zns_state_engine VERSION 1.0.0 LANGUAGES CXX)

set(CMAKE_CXX_STANDARD 17)
set(CMAKE_CXX_STANDARD_REQUIRED ON)
set(CMAKE_CXX_EXTENSIONS OFF)

find_package(Threads REQUIRED)

add_library(zns STATIC src/zns.cpp)
add_library(zns::zns ALIAS zns)
add_library(zns_engine ALIAS zns)
target_compile_features(zns PUBLIC cxx_std_17)
target_include_directories(
    zns
    PUBLIC
        $<BUILD_INTERFACE:${CMAKE_CURRENT_SOURCE_DIR}/include>
        $<INSTALL_INTERFACE:include>)
target_link_libraries(zns PUBLIC Threads::Threads)

if(CMAKE_CXX_COMPILER_ID MATCHES "GNU|Clang")
    target_compile_options(
        zns
        PRIVATE
            -Wall
            -Wextra
            -Wconversion
            -Werror
            -Wpedantic)
elseif(MSVC)
    target_compile_options(zns PRIVATE /W4 /WX)
endif()

if(CMAKE_SOURCE_DIR STREQUAL PROJECT_SOURCE_DIR)
    set(ZNS_TESTS_DEFAULT ON)
else()
    set(ZNS_TESTS_DEFAULT OFF)
endif()

option(ZNS_BUILD_TESTS "Build the ZNS engine test suite" ${ZNS_TESTS_DEFAULT})

if(ZNS_BUILD_TESTS)
    enable_testing()

    add_executable(zns_tests tests/zns_tests.cpp)
    target_link_libraries(zns_tests PRIVATE zns::zns)

    if(CMAKE_CXX_COMPILER_ID MATCHES "GNU|Clang")
        target_compile_options(
            zns_tests
            PRIVATE
                -Wall
                -Wextra
                -Wconversion
                -Werror
                -Wpedantic)
    elseif(MSVC)
        target_compile_options(zns_tests PRIVATE /W4 /WX)
    endif()

    add_test(NAME zns_tests COMMAND zns_tests)
endif()
