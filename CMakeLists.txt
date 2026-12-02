cmake_minimum_required(VERSION 3.16)
project(ecbuild LANGUAGES CXX)

set(CMAKE_CXX_STANDARD 17)
set(CMAKE_CXX_STANDARD_REQUIRED ON)
set(CMAKE_CXX_EXTENSIONS OFF)

find_package(Threads REQUIRED)

add_library(ecbuild INTERFACE)
add_library(ecbuild::ecbuild ALIAS ecbuild)
target_include_directories(
  ecbuild
  INTERFACE
    $<BUILD_INTERFACE:${CMAKE_CURRENT_SOURCE_DIR}/include>
    $<INSTALL_INTERFACE:include>)
target_compile_features(ecbuild INTERFACE cxx_std_17)
target_link_libraries(ecbuild INTERFACE Threads::Threads)

include(CTest)
if(BUILD_TESTING)
  add_executable(ecbuild_tests tests/ecbuild_tests.cpp)
  target_link_libraries(ecbuild_tests PRIVATE ecbuild)
  if(CMAKE_CXX_COMPILER_ID MATCHES "GNU|Clang")
    target_compile_options(
      ecbuild_tests PRIVATE -Wall -Wextra -Wpedantic)
  endif()
  add_test(NAME ecbuild_tests COMMAND ecbuild_tests)
endif()

include(GNUInstallDirs)
install(DIRECTORY include/ DESTINATION ${CMAKE_INSTALL_INCLUDEDIR})
