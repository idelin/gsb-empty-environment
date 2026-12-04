cmake_minimum_required(VERSION 3.16)
project(xlog_cil_ail LANGUAGES CXX)

set(CMAKE_CXX_STANDARD 17)
set(CMAKE_CXX_STANDARD_REQUIRED ON)
set(CMAKE_CXX_EXTENSIONS OFF)

add_library(xlog
    src/record.cpp
    src/circular_log.cpp
    src/cil.cpp
    src/ail.cpp
    src/log_manager.cpp
)
target_include_directories(xlog PUBLIC ${CMAKE_CURRENT_SOURCE_DIR}/include)
target_compile_options(xlog PRIVATE
    -Wall -Wextra -Wconversion -Wsign-conversion -Wpedantic -Werror
)

find_package(Threads REQUIRED)
target_link_libraries(xlog PUBLIC Threads::Threads)

enable_testing()
add_subdirectory(tests)
