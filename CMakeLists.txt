cmake_minimum_required(VERSION 3.16)
project(w07_ab176bd003 CXX)
set(CMAKE_CXX_STANDARD 17)
set(CMAKE_CXX_STANDARD_REQUIRED ON)
set(CMAKE_CXX_EXTENSIONS OFF)

add_library(nios2_tlb_isolation INTERFACE)
target_include_directories(nios2_tlb_isolation
    INTERFACE
        $<BUILD_INTERFACE:${CMAKE_CURRENT_SOURCE_DIR}/include>
        $<INSTALL_INTERFACE:include>)
target_compile_features(nios2_tlb_isolation INTERFACE cxx_std_17)

add_library(nios2::tlb_isolation ALIAS nios2_tlb_isolation)
add_library(tlb_isolation ALIAS nios2_tlb_isolation)

include(CTest)
if(BUILD_TESTING)
    add_executable(tlb_isolation_tests tests/tlb_isolation_tests.cpp)
    target_link_libraries(tlb_isolation_tests PRIVATE nios2_tlb_isolation)
    if(CMAKE_CXX_COMPILER_ID MATCHES "Clang|GNU")
        target_compile_options(tlb_isolation_tests PRIVATE -Wall -Wextra -Wpedantic)
    endif()
    add_test(NAME tlb_isolation_tests COMMAND tlb_isolation_tests)
endif()
