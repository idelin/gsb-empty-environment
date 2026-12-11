cmake_minimum_required(VERSION 3.16)
project(mxf_klv_example LANGUAGES CXX)

set(CMAKE_CXX_STANDARD 20)
set(CMAKE_CXX_STANDARD_REQUIRED ON)
set(CMAKE_CXX_EXTENSIONS OFF)

find_package(mxf_klv 1.0 REQUIRED)

add_executable(mxf_klv_example stream_decode.cpp)
target_link_libraries(mxf_klv_example PRIVATE mxf_klv::mxf_klv)
