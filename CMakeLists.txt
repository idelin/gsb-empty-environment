cmake_minimum_required(VERSION 3.16)

project(w29_faf95f6bfe LANGUAGES CXX)

set(CMAKE_CXX_STANDARD 17)
set(CMAKE_CXX_STANDARD_REQUIRED ON)
set(CMAKE_CXX_EXTENSIONS OFF)

if(APPLE)
    find_program(
        AMDVI_CLT_AR
        NAMES ar
        PATHS /Library/Developer/CommandLineTools/usr/bin
        NO_DEFAULT_PATH)
    find_program(
        AMDVI_CLT_RANLIB
        NAMES ranlib
        PATHS /Library/Developer/CommandLineTools/usr/bin
        NO_DEFAULT_PATH)
    if(AMDVI_CLT_AR)
        set(CMAKE_AR "${AMDVI_CLT_AR}" CACHE FILEPATH "" FORCE)
    endif()
    if(AMDVI_CLT_RANLIB)
        set(CMAKE_RANLIB "${AMDVI_CLT_RANLIB}" CACHE FILEPATH "" FORCE)
    endif()
endif()

option(AMDVI_BUILD_TESTS "Build the AMD-Vi guard unit tests" ON)

add_library(amdvi_guard STATIC src/amdvi_guard.cpp)
add_library(amdvi_guard::amdvi_guard ALIAS amdvi_guard)

target_include_directories(
    amdvi_guard
    PUBLIC
        $<BUILD_INTERFACE:${CMAKE_CURRENT_SOURCE_DIR}/include>
        $<INSTALL_INTERFACE:include>)

target_compile_features(amdvi_guard PUBLIC cxx_std_17)
target_compile_options(
    amdvi_guard
    PRIVATE
        -Wall
        -Wextra
        -Wconversion
        -Werror)

if(AMDVI_BUILD_TESTS)
    enable_testing()

    add_executable(amdvi_guard_tests tests/amdvi_guard_tests.cpp)
    target_link_libraries(amdvi_guard_tests PRIVATE amdvi_guard::amdvi_guard)
    target_compile_options(
        amdvi_guard_tests
        PRIVATE
            -Wall
            -Wextra
            -Wconversion
            -Werror)

    add_test(NAME amdvi_guard_tests COMMAND amdvi_guard_tests)
endif()

include(GNUInstallDirs)
install(
    TARGETS amdvi_guard
    ARCHIVE DESTINATION ${CMAKE_INSTALL_LIBDIR})
install(DIRECTORY include/ DESTINATION ${CMAKE_INSTALL_INCLUDEDIR})
