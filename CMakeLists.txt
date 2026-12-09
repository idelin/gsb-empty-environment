cmake_minimum_required(VERSION 3.16)
project(w10_5508648a95 CXX)
set(CMAKE_CXX_STANDARD 17)
set(CMAKE_CXX_STANDARD_REQUIRED ON)
set(CMAKE_CXX_EXTENSIONS OFF)

if(NOT CMAKE_BUILD_TYPE AND NOT CMAKE_CONFIGURATION_TYPES)
  set(CMAKE_BUILD_TYPE Release CACHE STRING "Build type" FORCE)
endif()

add_library(gsb_weighted_moments INTERFACE)
target_include_directories(gsb_weighted_moments
  INTERFACE "${CMAKE_CURRENT_SOURCE_DIR}/include")
target_compile_features(gsb_weighted_moments INTERFACE cxx_std_17)

option(GSB_BUILD_TESTS "Build weighted moments regression tests" ON)
option(GSB_BUILD_BENCHMARKS "Build weighted moments throughput benchmark" ON)

if(GSB_BUILD_TESTS)
  enable_testing()
  add_executable(weighted_moments_test tests/weighted_moments_test.cpp)
  target_link_libraries(weighted_moments_test PRIVATE gsb_weighted_moments)
  if(CMAKE_CXX_COMPILER_ID MATCHES "GNU|Clang|AppleClang")
    target_compile_options(weighted_moments_test PRIVATE
      -Wall -Wextra -Wpedantic -Wshadow)
  endif()
  add_test(NAME weighted_moments_test COMMAND weighted_moments_test)
endif()

if(GSB_BUILD_BENCHMARKS)
  add_executable(weighted_moments_bench benchmark/throughput.cpp)
  target_link_libraries(weighted_moments_bench PRIVATE gsb_weighted_moments)
  if(CMAKE_CXX_COMPILER_ID MATCHES "GNU|Clang|AppleClang")
    target_compile_options(weighted_moments_bench PRIVATE
      -Wall -Wextra -Wpedantic)
  endif()
endif()

include(GNUInstallDirs)
install(TARGETS gsb_weighted_moments)
install(DIRECTORY "${CMAKE_CURRENT_SOURCE_DIR}/include/"
  DESTINATION "${CMAKE_INSTALL_INCLUDEDIR}")
