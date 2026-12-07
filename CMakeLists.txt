cmake_minimum_required(VERSION 3.16)
project(w08_e893d29bdc CXX)

set(CMAKE_CXX_STANDARD 17)
set(CMAKE_CXX_STANDARD_REQUIRED ON)
set(CMAKE_CXX_EXTENSIONS OFF)

if(APPLE)
    execute_process(
        COMMAND /usr/bin/ar --version
        RESULT_VARIABLE X86SEG_AR_PROBE
        OUTPUT_QUIET
        ERROR_QUIET
    )
    if(NOT X86SEG_AR_PROBE EQUAL 0)
        set(X86SEG_CLT_BIN "/Library/Developer/CommandLineTools/usr/bin")
        if(EXISTS "${X86SEG_CLT_BIN}/ar")
            set(CMAKE_AR "${X86SEG_CLT_BIN}/ar" CACHE FILEPATH "" FORCE)
        endif()
        if(EXISTS "${X86SEG_CLT_BIN}/ranlib")
            set(CMAKE_RANLIB "${X86SEG_CLT_BIN}/ranlib" CACHE FILEPATH "" FORCE)
        endif()
    endif()
endif()

option(X86SEG_BUILD_TESTS "Build x86seg unit tests" ON)

add_library(x86seg STATIC src/x86seg.cpp)
target_include_directories(
    x86seg
    PUBLIC
        $<BUILD_INTERFACE:${CMAKE_CURRENT_SOURCE_DIR}/include>
        $<INSTALL_INTERFACE:include>
)
target_compile_options(x86seg PRIVATE -Wall -Wextra -Wpedantic)

if(X86SEG_BUILD_TESTS)
    enable_testing()
    add_executable(x86seg_tests tests/test_x86seg.cpp)
    target_link_libraries(x86seg_tests PRIVATE x86seg)
    target_compile_options(x86seg_tests PRIVATE -Wall -Wextra -Wpedantic)
    add_test(NAME x86seg_tests COMMAND x86seg_tests)
endif()
