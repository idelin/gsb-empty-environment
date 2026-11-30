cmake_minimum_required(VERSION 3.16)
project(w01_a0d0870802 CXX)
set(CMAKE_CXX_STANDARD 17)
set(CMAKE_CXX_STANDARD_REQUIRED ON)

add_library(quic_connection_id
  src/connection_id_manager.cpp
)
target_include_directories(quic_connection_id PUBLIC
  ${CMAKE_CURRENT_SOURCE_DIR}/include
)

include(CTest)
if(BUILD_TESTING)
  add_executable(connection_id_manager_test
    tests/connection_id_manager_test.cpp
  )
  target_link_libraries(connection_id_manager_test PRIVATE quic_connection_id)
  add_test(NAME connection_id_manager_test COMMAND connection_id_manager_test)
endif()
