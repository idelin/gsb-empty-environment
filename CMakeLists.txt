cmake_minimum_required(VERSION 3.16)
project(mig_control_plane CXX)

set(CMAKE_CXX_STANDARD 17)
set(CMAKE_CXX_STANDARD_REQUIRED ON)
set(CMAKE_CXX_EXTENSIONS OFF)

add_library(mig INTERFACE)
add_library(mig::mig ALIAS mig)
target_include_directories(mig INTERFACE ${CMAKE_CURRENT_SOURCE_DIR}/include)
target_compile_features(mig INTERFACE cxx_std_17)

if(CMAKE_CXX_COMPILER_ID MATCHES "GNU|Clang")
  target_compile_options(mig INTERFACE
    -Wall
    -Wextra
    -Wconversion
    -Werror
    -Wpedantic
  )
endif()

include(CTest)
if(BUILD_TESTING)
  add_executable(mig_tests tests/test_mig.cpp)
  target_link_libraries(mig_tests PRIVATE mig)
  add_test(NAME mig_tests COMMAND mig_tests)
endif()

add_executable(mig_demo examples/demo.cpp)
target_link_libraries(mig_demo PRIVATE mig)
