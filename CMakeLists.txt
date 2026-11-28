cmake_minimum_required(VERSION 3.16)
project(w29_7c86f27652 CXX)
set(CMAKE_CXX_STANDARD 17)
set(CMAKE_CXX_STANDARD_REQUIRED ON)
set(CMAKE_CXX_EXTENSIONS OFF)

set(HVSEC_WARNING_FLAGS -Wall -Wextra -Wconversion -Werror)

add_library(hvsec STATIC
  src/mpam.cpp
  src/spe.cpp
)
target_include_directories(hvsec PUBLIC ${CMAKE_CURRENT_SOURCE_DIR}/include)
target_compile_options(hvsec PRIVATE ${HVSEC_WARNING_FLAGS})

enable_testing()
add_executable(hvsec_tests
  tests/test_main.cpp
  tests/test_mpam.cpp
  tests/test_spe.cpp
)
target_include_directories(hvsec_tests PRIVATE ${CMAKE_CURRENT_SOURCE_DIR}/tests)
target_compile_options(hvsec_tests PRIVATE ${HVSEC_WARNING_FLAGS})
target_link_libraries(hvsec_tests PRIVATE hvsec)
add_test(NAME hvsec_tests COMMAND hvsec_tests)
