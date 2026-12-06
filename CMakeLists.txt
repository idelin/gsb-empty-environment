cmake_minimum_required(VERSION 3.16)
project(xcoff64_admission LANGUAGES CXX)

set(CMAKE_CXX_STANDARD 17)
set(CMAKE_CXX_STANDARD_REQUIRED ON)
set(CMAKE_CXX_EXTENSIONS OFF)

add_library(xcoff64_analyzer STATIC src/analyzer.cpp)
target_include_directories(
  xcoff64_analyzer
  PUBLIC
    $<BUILD_INTERFACE:${CMAKE_CURRENT_SOURCE_DIR}/include>
    $<INSTALL_INTERFACE:include>
)
target_compile_features(xcoff64_analyzer PUBLIC cxx_std_17)

if(MSVC)
  target_compile_options(xcoff64_analyzer PRIVATE /W4 /permissive-)
else()
  target_compile_options(xcoff64_analyzer PRIVATE -Wall -Wextra -Wpedantic)
endif()

include(CTest)
if(BUILD_TESTING)
  add_executable(xcoff64_tests tests/xcoff64_tests.cpp)
  target_link_libraries(xcoff64_tests PRIVATE xcoff64_analyzer)
  target_compile_features(xcoff64_tests PRIVATE cxx_std_17)
  add_test(NAME xcoff64_tests COMMAND xcoff64_tests)
endif()
