cmake_minimum_required(VERSION 3.16)
project(ps_175916f1d1 CXX)
set(CMAKE_CXX_STANDARD 17)
set(CMAKE_CXX_STANDARD_REQUIRED ON)

add_library(shadowkv STATIC src/shadowkv.cpp)
target_include_directories(shadowkv PUBLIC ${CMAKE_CURRENT_SOURCE_DIR}/include)
target_compile_options(shadowkv PRIVATE
  -std=c++17
  -Wall
  -Wextra
  -Wconversion
  -Werror
)

enable_testing()
add_executable(shadowkv_tests tests/test_shadowkv.cpp)
target_link_libraries(shadowkv_tests PRIVATE shadowkv pthread)
target_compile_options(shadowkv_tests PRIVATE
  -std=c++17
  -Wall
  -Wextra
  -Wconversion
  -Werror
)
add_test(NAME shadowkv_tests COMMAND shadowkv_tests)
