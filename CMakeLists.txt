cmake_minimum_required(VERSION 3.16)
project(ps_b42d956ffa CXX)
set(CMAKE_CXX_STANDARD 17)
set(CMAKE_CXX_STANDARD_REQUIRED ON)
set(CMAKE_CXX_EXTENSIONS OFF)

if(NOT CMAKE_BUILD_TYPE)
    set(CMAKE_BUILD_TYPE Release)
endif()

add_compile_options(-Wall -Wextra -Wpedantic)

add_library(mcbin STATIC
    src/protocol.cpp
    src/store.cpp
    src/session.cpp
)
target_include_directories(mcbin PUBLIC include)

enable_testing()
add_subdirectory(tests)

add_executable(mcbin_demo examples/demo.cpp)
target_link_libraries(mcbin_demo PRIVATE mcbin)
