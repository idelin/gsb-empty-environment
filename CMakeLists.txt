cmake_minimum_required(VERSION 3.16)
project(ps_b134bb4344 CXX)
set(CMAKE_CXX_STANDARD 17)
set(CMAKE_CXX_STANDARD_REQUIRED ON)

add_compile_options(-Wall -Wextra -Wconversion -Werror)

add_library(surf STATIC src/surf.cpp)
target_include_directories(surf PUBLIC ${CMAKE_CURRENT_SOURCE_DIR}/include)

add_executable(test_surf tests/test_surf.cpp)
target_link_libraries(test_surf PRIVATE surf)

enable_testing()
add_test(NAME test_surf COMMAND test_surf)
