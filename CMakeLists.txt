cmake_minimum_required(VERSION 3.16)
project(zarch_dat LANGUAGES CXX)

set(CMAKE_CXX_STANDARD 17)
set(CMAKE_CXX_STANDARD_REQUIRED ON)
set(CMAKE_CXX_EXTENSIONS OFF)

add_library(zarch_dat src/zarch_dat.cpp)
add_library(zarch::dat ALIAS zarch_dat)

target_include_directories(
    zarch_dat
    PUBLIC
        $<BUILD_INTERFACE:${CMAKE_CURRENT_SOURCE_DIR}/include>
        $<INSTALL_INTERFACE:include>
)
target_compile_features(zarch_dat PUBLIC cxx_std_17)

if(MSVC)
    target_compile_options(zarch_dat PRIVATE /W4)
else()
    target_compile_options(zarch_dat PRIVATE -Wall -Wextra -Wpedantic)
endif()

include(CTest)
if(BUILD_TESTING)
    add_executable(zarch_dat_tests tests/test_dat.cpp)
    target_link_libraries(zarch_dat_tests PRIVATE zarch_dat)
    target_compile_features(zarch_dat_tests PRIVATE cxx_std_17)
    add_test(NAME zarch_dat_tests COMMAND zarch_dat_tests)
endif()
