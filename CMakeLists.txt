cmake_minimum_required(VERSION 3.16)
project(msum_exact_minkowski VERSION 1.0.0 LANGUAGES CXX)

set(CMAKE_CXX_STANDARD 20)
set(CMAKE_CXX_STANDARD_REQUIRED ON)
set(CMAKE_CXX_EXTENSIONS OFF)

add_library(msum STATIC src/exact_minkowski.cpp)
target_include_directories(msum PUBLIC include)
target_compile_features(msum PUBLIC cxx_std_20)
if(MSVC)
  target_compile_options(msum PRIVATE /W4)
else()
  target_compile_options(msum PRIVATE -Wall -Wextra -Wpedantic)
endif()

include(GNUInstallDirs)
install(TARGETS msum
        ARCHIVE DESTINATION ${CMAKE_INSTALL_LIBDIR}
        RUNTIME DESTINATION ${CMAKE_INSTALL_BINDIR})
install(DIRECTORY include/ DESTINATION ${CMAKE_INSTALL_INCLUDEDIR})

option(MSUM_BUILD_TESTS "Build correctness tests" ON)
option(MSUM_BUILD_BENCHMARKS "Build benchmark executable" ON)

if(MSUM_BUILD_TESTS)
  enable_testing()
  add_executable(msum_tests tests/test_minkowski.cpp)
  target_link_libraries(msum_tests PRIVATE msum)
  add_test(NAME msum_tests COMMAND msum_tests)
endif()

if(MSUM_BUILD_BENCHMARKS)
  add_executable(msum_bench bench/benchmark.cpp)
  target_link_libraries(msum_bench PRIVATE msum)
endif()
