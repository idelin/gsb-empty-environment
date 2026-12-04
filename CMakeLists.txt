cmake_minimum_required(VERSION 3.16)
project(w05_a47aaeb9b8 CXX)
set(CMAKE_CXX_STANDARD 17)
set(CMAKE_CXX_STANDARD_REQUIRED ON)

add_library(zxmodel STATIC
    src/handle.cpp
    src/policy.cpp
    src/vmar.cpp
)
target_include_directories(zxmodel PUBLIC include)

option(ZXMODEL_BUILD_TESTS "Build zxmodel unit tests" ON)
if(ZXMODEL_BUILD_TESTS)
    enable_testing()
    add_executable(zxmodel_tests tests/test_main.cpp)
    target_link_libraries(zxmodel_tests PRIVATE zxmodel)
    add_test(NAME zxmodel_tests COMMAND zxmodel_tests)
endif()
