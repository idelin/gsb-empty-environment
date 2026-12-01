cmake_minimum_required(VERSION 3.16)
project(ddp_comm LANGUAGES CXX)

set(CMAKE_CXX_STANDARD 17)
set(CMAKE_CXX_STANDARD_REQUIRED ON)
set(CMAKE_CXX_EXTENSIONS OFF)

if(NOT CMAKE_BUILD_TYPE AND NOT CMAKE_CONFIGURATION_TYPES)
    set(CMAKE_BUILD_TYPE Release CACHE STRING "Build type" FORCE)
endif()

add_library(ddp_comm STATIC
    src/types.cpp
    src/partition.cpp
    src/schedule.cpp
    src/channel.cpp
    src/deterministic.cpp
    src/runner.cpp
)

add_library(ddp::ddp_comm ALIAS ddp_comm)

target_include_directories(ddp_comm PUBLIC
    $<BUILD_INTERFACE:${CMAKE_CURRENT_SOURCE_DIR}/include>
    $<INSTALL_INTERFACE:${CMAKE_INSTALL_INCLUDEDIR}>
)

find_package(Threads REQUIRED)
target_link_libraries(ddp_comm PUBLIC Threads::Threads)

target_compile_options(ddp_comm PRIVATE
    -std=c++17
    -Wall
    -Wextra
    -Wconversion
    -Werror
    -Wpedantic
    -Wshadow
)

option(DDP_BUILD_TESTS "Build ddp_comm tests" ON)
option(DDP_BUILD_EXAMPLES "Build ddp_comm examples" ON)

if(DDP_BUILD_TESTS)
    enable_testing()
    add_executable(ddp_tests
        tests/main.cpp
        tests/test_partition.cpp
        tests/test_reduction.cpp
        tests/test_ring.cpp
        tests/test_tree.cpp
        tests/test_hierarchical.cpp
        tests/test_deterministic.cpp
        tests/test_fault.cpp
        tests/test_facade.cpp
    )
    target_link_libraries(ddp_tests PRIVATE ddp_comm)
    target_compile_options(ddp_tests PRIVATE
        -std=c++17 -Wall -Wextra -Wconversion -Werror -Wpedantic -Wshadow
    )
    add_test(NAME ddp_tests COMMAND ddp_tests)
endif()

if(DDP_BUILD_EXAMPLES)
    add_executable(ddp_demo examples/demo.cpp)
    target_link_libraries(ddp_demo PRIVATE ddp_comm)
    target_compile_options(ddp_demo PRIVATE
        -std=c++17 -Wall -Wextra -Wconversion -Werror -Wpedantic -Wshadow
    )
endif()

include(GNUInstallDirs)
install(TARGETS ddp_comm
    EXPORT ddp_commTargets
    ARCHIVE DESTINATION ${CMAKE_INSTALL_LIBDIR}
    LIBRARY DESTINATION ${CMAKE_INSTALL_LIBDIR}
    RUNTIME DESTINATION ${CMAKE_INSTALL_BINDIR}
)
install(DIRECTORY include/ddp_comm
    DESTINATION ${CMAKE_INSTALL_INCLUDEDIR}
)
install(EXPORT ddp_commTargets
    FILE ddp_commTargets.cmake
    NAMESPACE ddp::
    DESTINATION ${CMAKE_INSTALL_LIBDIR}/cmake/ddp_comm
)

include(CMakePackageConfigHelpers)
configure_package_config_file(
    ${CMAKE_CURRENT_SOURCE_DIR}/cmake/ddp_commConfig.cmake.in
    ${CMAKE_CURRENT_BINARY_DIR}/ddp_commConfig.cmake
    INSTALL_DESTINATION ${CMAKE_INSTALL_LIBDIR}/cmake/ddp_comm
)
write_basic_package_version_file(
    ${CMAKE_CURRENT_BINARY_DIR}/ddp_commConfigVersion.cmake
    VERSION 1.0.0
    COMPATIBILITY SameMajorVersion
)
install(FILES
    ${CMAKE_CURRENT_BINARY_DIR}/ddp_commConfig.cmake
    ${CMAKE_CURRENT_BINARY_DIR}/ddp_commConfigVersion.cmake
    DESTINATION ${CMAKE_INSTALL_LIBDIR}/cmake/ddp_comm
)
