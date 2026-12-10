cmake_minimum_required(VERSION 3.16)

project(w11_7c96394e94 LANGUAGES CXX)

add_library(robust_stats INTERFACE)
target_include_directories(
  robust_stats
  INTERFACE
    $<BUILD_INTERFACE:${CMAKE_CURRENT_SOURCE_DIR}/include>
    $<INSTALL_INTERFACE:include>)
target_compile_features(robust_stats INTERFACE cxx_std_20)

option(ROBUST_STATS_BUILD_TESTS "Build robust statistics tests" ON)
if(ROBUST_STATS_BUILD_TESTS)
  enable_testing()
  add_executable(robust_stats_tests tests/robust_stats_tests.cpp)
  target_link_libraries(robust_stats_tests PRIVATE robust_stats)
  target_compile_features(robust_stats_tests PRIVATE cxx_std_20)
  if(CMAKE_CXX_COMPILER_ID MATCHES "Clang|GNU")
    target_compile_options(
      robust_stats_tests PRIVATE -Wall -Wextra -Wpedantic -Wconversion)
  endif()
  add_test(NAME robust_stats_tests COMMAND robust_stats_tests)
endif()

include(GNUInstallDirs)
install(FILES include/robust_stats.hpp
        DESTINATION ${CMAKE_INSTALL_INCLUDEDIR})
install(FILES include/telemetry/robust_stats.hpp
        DESTINATION ${CMAKE_INSTALL_INCLUDEDIR}/telemetry)
