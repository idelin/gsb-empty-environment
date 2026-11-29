cmake_minimum_required(VERSION 3.16)
project(w29_c42a32096c CXX)
set(CMAKE_CXX_STANDARD 17)
set(CMAKE_CXX_STANDARD_REQUIRED ON)
set(CMAKE_CXX_EXTENSIONS OFF)

add_library(evtx STATIC
    src/evtx_crc32.cpp
    src/evtx_parser.cpp
    src/evtx_binxml.cpp
)
target_include_directories(evtx PUBLIC
    ${CMAKE_CURRENT_SOURCE_DIR}/include
    ${CMAKE_CURRENT_SOURCE_DIR}/src
)
target_compile_options(evtx PRIVATE -Wall -Wextra -Wconversion -Werror)

enable_testing()
add_executable(evtx_tests
    tests/evtx_test_main.cpp
    tests/evtx_test_builder.cpp
    tests/evtx_test_cases.cpp
)
target_include_directories(evtx_tests PRIVATE
    ${CMAKE_CURRENT_SOURCE_DIR}/include
    ${CMAKE_CURRENT_SOURCE_DIR}/src
    ${CMAKE_CURRENT_SOURCE_DIR}/tests
)
target_link_libraries(evtx_tests PRIVATE evtx)
target_compile_options(evtx_tests PRIVATE -Wall -Wextra -Wconversion -Werror)
add_test(NAME evtx_tests COMMAND evtx_tests)
