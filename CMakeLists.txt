cmake_minimum_required(VERSION 3.16)
project(w06_c98e3edc2c CXX)
set(CMAKE_CXX_STANDARD 17)
set(CMAKE_CXX_STANDARD_REQUIRED ON)

if(APPLE)
    get_filename_component(PMF_REAL_CXX_COMPILER "${CMAKE_CXX_COMPILER}" REALPATH)
    get_filename_component(PMF_TOOLCHAIN_BIN_DIR "${PMF_REAL_CXX_COMPILER}" DIRECTORY)
    if(EXISTS "${PMF_TOOLCHAIN_BIN_DIR}/ar")
        set(CMAKE_AR "${PMF_TOOLCHAIN_BIN_DIR}/ar" CACHE FILEPATH "Archive tool" FORCE)
        if(EXISTS "${PMF_TOOLCHAIN_BIN_DIR}/ranlib")
            set(CMAKE_RANLIB "${PMF_TOOLCHAIN_BIN_DIR}/ranlib" CACHE FILEPATH "Ranlib tool" FORCE)
        endif()
    endif()
endif()

if(NOT CMAKE_BUILD_TYPE AND NOT CMAKE_CONFIGURATION_TYPES)
    set(CMAKE_BUILD_TYPE Debug CACHE STRING "Build type" FORCE)
endif()

add_library(pmf_engine STATIC
    src/pmf_crypto.cpp
    src/pmf_engine.cpp
)

target_include_directories(pmf_engine PUBLIC
    ${CMAKE_CURRENT_SOURCE_DIR}/include
)

target_compile_options(pmf_engine PRIVATE
    -Wall
    -Wextra
    -Wpedantic
    -Werror
)

enable_testing()

add_executable(pmf_engine_tests
    tests/pmf_engine_tests.cpp
)

target_link_libraries(pmf_engine_tests PRIVATE pmf_engine)
target_compile_options(pmf_engine_tests PRIVATE
    -Wall
    -Wextra
    -Wpedantic
    -Werror
)

add_test(NAME pmf_engine_tests COMMAND pmf_engine_tests)
