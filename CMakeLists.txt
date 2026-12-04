cmake_minimum_required(VERSION 3.16)
project(ps_8a7aec7819 CXX)

set(CMAKE_CXX_STANDARD 17)
set(CMAKE_CXX_STANDARD_REQUIRED ON)
set(CMAKE_CXX_EXTENSIONS OFF)

if(NOT CMAKE_BUILD_TYPE AND NOT CMAKE_CONFIGURATION_TYPES)
    set(CMAKE_BUILD_TYPE Release CACHE STRING "Build type" FORCE)
endif()

add_library(toast STATIC
    src/pglz.cpp
    src/pointer.cpp
    src/chunk_store.cpp
    src/engine.cpp
    src/row_codec.cpp
)

target_include_directories(toast PUBLIC
    ${CMAKE_CURRENT_SOURCE_DIR}/include
)

target_compile_options(toast PRIVATE
    -Wall
    -Wextra
    -Wconversion
    -Wpedantic
    -Werror
)

enable_testing()

add_executable(toast_tests tests/test_toast.cpp)
target_link_libraries(toast_tests PRIVATE toast)
target_compile_options(toast_tests PRIVATE
    -Wall
    -Wextra
    -Wconversion
    -Wpedantic
    -Werror
)

add_test(NAME toast_tests COMMAND toast_tests)

add_executable(toast_demo examples/demo.cpp)
target_link_libraries(toast_demo PRIVATE toast)
target_compile_options(toast_demo PRIVATE
    -Wall
    -Wextra
    -Wconversion
    -Wpedantic
    -Werror
)
