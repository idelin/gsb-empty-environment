cmake_minimum_required(VERSION 3.16)
project(btf_core VERSION 1.0.0 LANGUAGES CXX)

set(CMAKE_CXX_STANDARD 17)
set(CMAKE_CXX_STANDARD_REQUIRED ON)
set(CMAKE_CXX_EXTENSIONS OFF)

# Header-only, zero-dependency BTF + CO-RE library interface.
add_library(btf_core INTERFACE)
add_library(btf_core::btf_core ALIAS btf_core)
target_include_directories(
  btf_core
  INTERFACE
    $<BUILD_INTERFACE:${CMAKE_CURRENT_SOURCE_DIR}/include>
    $<INSTALL_INTERFACE:include>)
target_compile_features(btf_core INTERFACE cxx_std_17)

option(BTF_CORE_BUILD_TESTS "Build the btf_core unit tests" ON)

if(BTF_CORE_BUILD_TESTS)
  enable_testing()

  add_executable(btf_core_tests tests/test_btf_core.cpp)
  target_link_libraries(btf_core_tests PRIVATE btf_core::btf_core)
  target_include_directories(
    btf_core_tests PRIVATE ${CMAKE_CURRENT_SOURCE_DIR}/tests)

  if(CMAKE_CXX_COMPILER_ID MATCHES "GNU|Clang")
    target_compile_options(
      btf_core_tests PRIVATE -Wall -Wextra -Wconversion -Werror)
  endif()

  add_test(NAME btf_core_tests COMMAND btf_core_tests)
endif()

include(GNUInstallDirs)
install(FILES include/btf_core.hpp DESTINATION ${CMAKE_INSTALL_INCLUDEDIR})
