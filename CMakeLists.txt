cmake_minimum_required(VERSION 3.16)
project(udf_archive CXX)

set(CMAKE_CXX_STANDARD 17)
set(CMAKE_CXX_STANDARD_REQUIRED ON)
set(CMAKE_CXX_EXTENSIONS OFF)

add_library(udf_archive STATIC
  src/udf_archive.cpp
)
target_include_directories(udf_archive PUBLIC
  "${CMAKE_CURRENT_SOURCE_DIR}/include"
)
target_compile_options(udf_archive PRIVATE
  -Wall
  -Wextra
  -Wconversion
  -Werror
  -Wpedantic
)

enable_testing()
add_executable(udf_tests
  tests/test_udf.cpp
)
target_link_libraries(udf_tests PRIVATE udf_archive)
target_compile_options(udf_tests PRIVATE
  -Wall
  -Wextra
  -Wconversion
  -Werror
  -Wpedantic
)
add_test(NAME udf_archive_tests COMMAND udf_tests)
set_tests_properties(udf_archive_tests PROPERTIES
  ENVIRONMENT "TMPDIR=${CMAKE_CURRENT_BINARY_DIR}"
)

add_executable(udf_inspect
  tools/udf_inspect.cpp
)
target_link_libraries(udf_inspect PRIVATE udf_archive)
target_compile_options(udf_inspect PRIVATE
  -Wall
  -Wextra
  -Wconversion
  -Werror
  -Wpedantic
)
