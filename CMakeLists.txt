cmake_minimum_required(VERSION 3.16)
project(ctfcheck CXX)

set(CMAKE_CXX_STANDARD 17)
set(CMAKE_CXX_STANDARD_REQUIRED ON)
set(CMAKE_CXX_EXTENSIONS OFF)

add_library(ctfcheck STATIC src/ctf_check.cpp)
target_include_directories(ctfcheck PUBLIC
    ${CMAKE_CURRENT_SOURCE_DIR}/include
)
target_compile_features(ctfcheck PUBLIC cxx_std_17)

if(MSVC)
    target_compile_options(ctfcheck PRIVATE /W4)
else()
    target_compile_options(ctfcheck PRIVATE -Wall -Wextra -Wpedantic)
endif()

include(CTest)
if(BUILD_TESTING)
    add_executable(ctfcheck_tests tests/ctf_check_tests.cpp)
    target_link_libraries(ctfcheck_tests PRIVATE ctfcheck)
    if(MSVC)
        target_compile_options(ctfcheck_tests PRIVATE /W4)
    else()
        target_compile_options(ctfcheck_tests PRIVATE -Wall -Wextra -Wpedantic)
    endif()
    add_test(NAME ctfcheck_tests COMMAND ctfcheck_tests)
endif()
