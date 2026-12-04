cmake_minimum_required(VERSION 3.16)
project(ps_5e0db90eb6 CXX)

set(CMAKE_CXX_STANDARD 17)
set(CMAKE_CXX_STANDARD_REQUIRED ON)
set(CMAKE_CXX_EXTENSIONS OFF)

if(NOT CMAKE_BUILD_TYPE AND NOT CMAKE_CONFIGURATION_TYPES)
  set(CMAKE_BUILD_TYPE Release CACHE STRING "Build type" FORCE)
endif()

add_library(mvcc STATIC src/mvcc_engine.cpp)
target_include_directories(mvcc PUBLIC
  ${CMAKE_CURRENT_SOURCE_DIR}/include)
target_compile_options(mvcc PRIVATE
  -Wall -Wextra -Wconversion -Werror)

find_package(Threads REQUIRED)

add_executable(mvcc_tests tests/mvcc_test.cpp)
target_link_libraries(mvcc_tests PRIVATE mvcc Threads::Threads)
target_compile_options(mvcc_tests PRIVATE
  -Wall -Wextra -Wconversion -Werror)

add_executable(mvcc_demo examples/demo.cpp)
target_link_libraries(mvcc_demo PRIVATE mvcc Threads::Threads)
target_compile_options(mvcc_demo PRIVATE
  -Wall -Wextra -Wconversion -Werror)

enable_testing()
add_test(NAME mvcc_tests COMMAND mvcc_tests)

# Convenience target: build everything and run the suite with the exact flags.
add_custom_target(check
  COMMAND ${CMAKE_CTEST_COMMAND} --output-on-failure
  DEPENDS mvcc_tests
  WORKING_DIRECTORY ${CMAKE_BINARY_DIR})
