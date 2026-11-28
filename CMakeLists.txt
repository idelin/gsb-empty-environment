cmake_minimum_required(VERSION 3.16)
project(cgmem VERSION 1.0.0 LANGUAGES CXX)

set(CMAKE_CXX_STANDARD 17)
set(CMAKE_CXX_STANDARD_REQUIRED ON)
set(CMAKE_CXX_EXTENSIONS OFF)

add_library(cgmem INTERFACE)
target_include_directories(
    cgmem
    INTERFACE $<BUILD_INTERFACE:${CMAKE_CURRENT_SOURCE_DIR}/include>
              $<INSTALL_INTERFACE:include>)
target_compile_features(cgmem INTERFACE cxx_std_17)

option(CGMEM_BUILD_TESTS "Build the acceptance and property tests" ON)
option(CGMEM_BUILD_DEMO "Build the node-daemon demo" ON)
option(CGMEM_SANITIZE "Build tests with ASan and UBSan" OFF)

if(MSVC)
    set(CGMEM_WARNINGS /W4 /permissive-)
else()
    set(CGMEM_WARNINGS
        -Wall
        -Wextra
        -Wconversion
        -Werror
        -Wshadow
        -Wundef)
endif()

if(CGMEM_BUILD_TESTS)
    enable_testing()

    add_executable(cgmem_tests tests/test_cgroup_mem.cpp)
    target_link_libraries(cgmem_tests PRIVATE cgmem)
    target_compile_options(cgmem_tests PRIVATE ${CGMEM_WARNINGS})
    add_test(NAME cgmem_tests COMMAND cgmem_tests)

    # Exercise the portable no-__int128 arithmetic path as well.
    add_executable(cgmem_tests_no_int128 tests/test_cgroup_mem.cpp)
    target_link_libraries(cgmem_tests_no_int128 PRIVATE cgmem)
    target_compile_definitions(cgmem_tests_no_int128 PRIVATE CGMEM_NO_INT128)
    target_compile_options(cgmem_tests_no_int128 PRIVATE ${CGMEM_WARNINGS})
    add_test(NAME cgmem_tests_no_int128 COMMAND cgmem_tests_no_int128)

    if(CGMEM_SANITIZE)
        foreach(target cgmem_tests cgmem_tests_no_int128)
            target_compile_options(
                ${target} PRIVATE -fsanitize=address,undefined
                                  -fno-omit-frame-pointer)
            target_link_options(${target} PRIVATE -fsanitize=address,undefined)
        endforeach()
    endif()
endif()

if(CGMEM_BUILD_DEMO)
    add_executable(cgmem_demo examples/daemon_demo.cpp)
    target_link_libraries(cgmem_demo PRIVATE cgmem)
    target_compile_options(cgmem_demo PRIVATE ${CGMEM_WARNINGS})
endif()

include(GNUInstallDirs)
install(DIRECTORY include/ DESTINATION ${CMAKE_INSTALL_INCLUDEDIR})
install(TARGETS cgmem EXPORT cgmemTargets)
install(
    EXPORT cgmemTargets
    NAMESPACE cgmem::
    DESTINATION ${CMAKE_INSTALL_LIBDIR}/cmake/cgmem)
