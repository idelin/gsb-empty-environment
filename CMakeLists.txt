cmake_minimum_required(VERSION 3.16)
project(olc_art LANGUAGES CXX)

set(CMAKE_CXX_STANDARD 17)
set(CMAKE_CXX_STANDARD_REQUIRED ON)
set(CMAKE_CXX_EXTENSIONS OFF)

add_library(olc_art INTERFACE)
add_library(art::art ALIAS olc_art)
target_include_directories(olc_art INTERFACE
  $<BUILD_INTERFACE:${CMAKE_CURRENT_SOURCE_DIR}/include>
  $<INSTALL_INTERFACE:include>)
target_compile_features(olc_art INTERFACE cxx_std_17)

option(OLC_ART_BUILD_TESTS "Build the ART concurrency tests" ON)
option(OLC_ART_WARNINGS_AS_ERRORS "Treat compiler warnings as errors" ON)

if(OLC_ART_BUILD_TESTS)
  enable_testing()
  find_package(Threads REQUIRED)

  add_executable(olc_art_tests tests/test_art.cpp)
  target_link_libraries(olc_art_tests PRIVATE art::art Threads::Threads)

  if(CMAKE_CXX_COMPILER_ID MATCHES "GNU|Clang")
    target_compile_options(olc_art_tests PRIVATE
      -Wall -Wextra -Wconversion)
    if(OLC_ART_WARNINGS_AS_ERRORS)
      target_compile_options(olc_art_tests PRIVATE -Werror)
    endif()
  endif()

  add_test(NAME olc_art_tests COMMAND olc_art_tests)
endif()
