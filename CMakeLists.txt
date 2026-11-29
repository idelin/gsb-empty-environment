cmake_minimum_required(VERSION 3.16)
project(cgroup_io_scheduler LANGUAGES CXX)

set(CMAKE_CXX_STANDARD 17)
set(CMAKE_CXX_STANDARD_REQUIRED ON)
set(CMAKE_CXX_EXTENSIONS OFF)

add_library(cgroup_io_scheduler INTERFACE)
add_library(cgroup_io::scheduler ALIAS cgroup_io_scheduler)
target_compile_features(cgroup_io_scheduler INTERFACE cxx_std_17)
target_include_directories(
    cgroup_io_scheduler
    INTERFACE
        $<BUILD_INTERFACE:${CMAKE_CURRENT_SOURCE_DIR}/include>
        $<INSTALL_INTERFACE:include>
)

add_library(cgroup_io_warnings INTERFACE)
target_compile_options(
    cgroup_io_warnings
    INTERFACE
        -Wall
        -Wextra
        -Wconversion
        -Werror
)

include(CTest)
if(BUILD_TESTING)
    add_executable(cgroup_io_tests tests/test_scheduler.cpp)
    target_link_libraries(
        cgroup_io_tests
        PRIVATE
            cgroup_io::scheduler
            cgroup_io_warnings
    )
    add_test(NAME cgroup_io_tests COMMAND cgroup_io_tests)

    add_executable(cgroup_io_example examples/basic.cpp)
    target_link_libraries(
        cgroup_io_example
        PRIVATE
            cgroup_io::scheduler
            cgroup_io_warnings
    )
endif()

include(GNUInstallDirs)
install(TARGETS cgroup_io_scheduler EXPORT cgroup_io_scheduler_targets)
install(FILES include/cgroup_io_scheduler.hpp
        DESTINATION ${CMAKE_INSTALL_INCLUDEDIR})
install(EXPORT cgroup_io_scheduler_targets
        FILE cgroup_io_scheduler_targets.cmake
        NAMESPACE cgroup_io::
        DESTINATION ${CMAKE_INSTALL_LIBDIR}/cmake/cgroup_io_scheduler)
