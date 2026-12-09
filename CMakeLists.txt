cmake_minimum_required(VERSION 3.16)
project(w10b4_7f77d744bd CXX)
set(CMAKE_CXX_STANDARD 17)
set(CMAKE_CXX_STANDARD_REQUIRED ON)
set(CMAKE_CXX_EXTENSIONS OFF)

add_library(las14_stream STATIC
  src/las_stream.cpp
)
target_include_directories(las14_stream PUBLIC
  ${CMAKE_CURRENT_SOURCE_DIR}/include
)
target_compile_options(las14_stream PRIVATE
  -Wall
  -Wextra
  -Wpedantic
)

add_executable(las_bench tools/las_bench.cpp)
target_link_libraries(las_bench PRIVATE las14_stream)
target_compile_options(las_bench PRIVATE -Wall -Wextra -Wpedantic)

add_executable(las_generate tools/las_generate.cpp)
target_compile_options(las_generate PRIVATE -Wall -Wextra -Wpedantic)

add_executable(las_consumer_example examples/stream_consumer.cpp)
target_link_libraries(las_consumer_example PRIVATE las14_stream)
target_compile_options(las_consumer_example PRIVATE -Wall -Wextra -Wpedantic)

add_executable(test_las_stream tests/test_las_stream.cpp)
target_link_libraries(test_las_stream PRIVATE las14_stream)
target_compile_options(test_las_stream PRIVATE -Wall -Wextra -Wpedantic)

enable_testing()
add_test(NAME las_stream_tests COMMAND test_las_stream)
