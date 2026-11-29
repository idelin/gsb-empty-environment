cmake_minimum_required(VERSION 3.16)
project(tls13_record_guard CXX)

set(CMAKE_CXX_STANDARD 17)
set(CMAKE_CXX_STANDARD_REQUIRED ON)
set(CMAKE_CXX_EXTENSIONS OFF)

add_library(tls13_record_guard INTERFACE)
target_include_directories(
  tls13_record_guard
  INTERFACE ${CMAKE_CURRENT_SOURCE_DIR}/include)
target_compile_features(tls13_record_guard INTERFACE cxx_std_17)

if(MSVC)
  target_compile_options(tls13_record_guard INTERFACE /W4 /WX)
else()
  target_compile_options(
    tls13_record_guard
    INTERFACE -Wall -Wextra -Wconversion -Werror)
endif()

include(CTest)
if(BUILD_TESTING)
  add_executable(tls13_tests tests/test_tls13.cpp)
  target_link_libraries(tls13_tests PRIVATE tls13_record_guard)
  add_test(NAME tls13_tests COMMAND tls13_tests)
endif()
