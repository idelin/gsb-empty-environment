cmake_minimum_required(VERSION 3.16)

project(cgv2_governor VERSION 0.1.0 LANGUAGES CXX)

set(CMAKE_CXX_STANDARD 17)
set(CMAKE_CXX_STANDARD_REQUIRED ON)
set(CMAKE_CXX_EXTENSIONS OFF)

if(NOT CMAKE_BUILD_TYPE)
  set(CMAKE_BUILD_TYPE RelWithDebInfo)
endif()

add_library(cgv2
  src/fixed_point.cpp
  src/psi.cpp
  src/cgroup_tree.cpp
  src/protection.cpp
  src/reclaim.cpp
  src/oom.cpp
  src/governor.cpp
)

target_include_directories(cgv2 PUBLIC
  $<BUILD_INTERFACE:${CMAKE_CURRENT_SOURCE_DIR}/include>
  $<INSTALL_INTERFACE:include>
)

target_compile_options(cgv2 PRIVATE
  -Wall
  -Wextra
  -Wconversion
  -Werror
)

include(CTest)

if(BUILD_TESTING)
  add_executable(cgv2_tests
    tests/test_main.cpp
    tests/test_framework.cpp
    tests/test_fixed_point.cpp
    tests/test_tree.cpp
    tests/test_protection.cpp
    tests/test_reclaim.cpp
    tests/test_oom.cpp
  )
  target_link_libraries(cgv2_tests PRIVATE cgv2)
  target_compile_options(cgv2_tests PRIVATE
    -Wall
    -Wextra
    -Wconversion
    -Werror
  )
  add_test(NAME cgv2_units COMMAND cgv2_tests)
endif()
