cmake_minimum_required(VERSION 3.16)
project(w03_4f906c43ca CXX)
set(CMAKE_CXX_STANDARD 17)
set(CMAKE_CXX_STANDARD_REQUIRED ON)
set(CMAKE_CXX_EXTENSIONS OFF)

option(CXL_HDM_BUILD_TESTS "Build the CXL HDM validator unit tests" ON)

add_library(cxl_hdm OBJECT
    src/hdm_parser.cpp
    src/hdm_types.cpp
    src/hdm_validator.cpp
    src/hdm_topology.cpp
    src/hdm_router.cpp
    src/hdm_programmable.cpp
)
target_include_directories(cxl_hdm PUBLIC
    $<BUILD_INTERFACE:${CMAKE_CURRENT_SOURCE_DIR}/include>
)
target_compile_options(cxl_hdm PRIVATE -Wall -Wextra -Wpedantic)
set_target_properties(cxl_hdm PROPERTIES
    POSITION_INDEPENDENT_CODE ON
)

if(CXL_HDM_BUILD_TESTS)
    enable_testing()
    add_executable(cxl_hdm_tests
        tests/test_main.cpp
        tests/test_parser.cpp
        tests/test_validator.cpp
        tests/test_topology.cpp
        tests/test_router.cpp
        tests/test_programmable.cpp
    )
    target_link_libraries(cxl_hdm_tests PRIVATE $<TARGET_OBJECTS:cxl_hdm>)
    target_include_directories(cxl_hdm_tests PRIVATE
        ${CMAKE_CURRENT_SOURCE_DIR}/include
    )
    target_compile_options(cxl_hdm_tests PRIVATE -Wall -Wextra -Wpedantic)
    add_test(NAME cxl_hdm_tests COMMAND cxl_hdm_tests)
endif()
