cmake_minimum_required(VERSION 3.16)
project(ps_42451e4b82 CXX)

set(CMAKE_CXX_STANDARD 17)
set(CMAKE_CXX_STANDARD_REQUIRED ON)
set(CMAKE_CXX_EXTENSIONS OFF)

add_library(remat STATIC src/activation_scheduler.cpp)
add_library(remat::remat ALIAS remat)
add_library(activation_recompute ALIAS remat)
target_include_directories(remat PUBLIC ${CMAKE_CURRENT_SOURCE_DIR}/include)
target_compile_features(remat PUBLIC cxx_std_17)

include(CTest)
if(BUILD_TESTING)
    add_executable(remat_tests tests/test_activation_scheduler.cpp)
    target_link_libraries(remat_tests PRIVATE remat)
    add_test(NAME remat_tests COMMAND remat_tests)
endif()

add_executable(remat_cli tools/remat_cli.cpp)
target_link_libraries(remat_cli PRIVATE remat)
