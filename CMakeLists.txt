cmake_minimum_required(VERSION 3.16)
project(w08_2ff679900f CXX)
set(CMAKE_CXX_STANDARD 17)
set(CMAKE_CXX_STANDARD_REQUIRED ON)

add_library(tetra_aie
  src/sha256.cpp
  src/iv.cpp
  src/stream_cipher.cpp
  src/security_header.cpp
  src/key_store.cpp
  src/gateway.cpp
)
target_include_directories(tetra_aie PUBLIC include)

enable_testing()
foreach(case crypto iv rotation adjudication)
  add_executable(test_${case} tests/test_${case}.cpp)
  target_link_libraries(test_${case} PRIVATE tetra_aie)
  target_include_directories(test_${case} PRIVATE tests)
  add_test(NAME ${case} COMMAND test_${case})
endforeach()
