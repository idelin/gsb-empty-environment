cmake_minimum_required(VERSION 3.16)
project(jp2guard CXX)

set(CMAKE_CXX_STANDARD 17)
set(CMAKE_CXX_STANDARD_REQUIRED ON)
set(CMAKE_CXX_EXTENSIONS OFF)

add_library(jp2guard STATIC
    src/jp2guard.cpp
)
target_include_directories(jp2guard PUBLIC
    $<BUILD_INTERFACE:${CMAKE_CURRENT_SOURCE_DIR}/include>
    $<INSTALL_INTERFACE:include>
)
target_compile_features(jp2guard PUBLIC cxx_std_17)

if(MSVC)
    target_compile_options(jp2guard PRIVATE /W4)
else()
    target_compile_options(jp2guard PRIVATE -Wall -Wextra -Wpedantic)
endif()

add_executable(jp2guard_cli tools/jp2guard_cli.cpp)
target_link_libraries(jp2guard_cli PRIVATE jp2guard)

enable_testing()
add_executable(jp2guard_tests tests/jp2guard_tests.cpp)
target_link_libraries(jp2guard_tests PRIVATE jp2guard)
add_test(NAME jp2guard_tests COMMAND jp2guard_tests)

install(TARGETS jp2guard
    ARCHIVE DESTINATION lib
)
install(DIRECTORY include/ DESTINATION include)
