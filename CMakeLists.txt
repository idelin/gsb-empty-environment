cmake_minimum_required(VERSION 3.16)

project(ibrc_rc VERSION 1.0.0 LANGUAGES CXX)

option(IBRC_BUILD_TESTS "Build the ibrc dependency-free unit tests" ON)
option(IBRC_BUILD_EXAMPLES "Build the ibrc examples" ON)

add_library(ibrc INTERFACE)
add_library(ibrc::ibrc ALIAS ibrc)
target_compile_features(ibrc INTERFACE cxx_std_17)
target_include_directories(
    ibrc
    INTERFACE
        $<BUILD_INTERFACE:${CMAKE_CURRENT_SOURCE_DIR}/include>
        $<INSTALL_INTERFACE:include>)

include(GNUInstallDirs)
include(CMakePackageConfigHelpers)

install(DIRECTORY include/ibrc DESTINATION ${CMAKE_INSTALL_INCLUDEDIR})
install(FILES include/ibrc.hpp DESTINATION ${CMAKE_INSTALL_INCLUDEDIR})
install(TARGETS ibrc EXPORT ibrcTargets)
install(
    EXPORT ibrcTargets
    NAMESPACE ibrc::
    DESTINATION ${CMAKE_INSTALL_LIBDIR}/cmake/ibrc)

configure_package_config_file(
    cmake/ibrcConfig.cmake.in
    ${CMAKE_CURRENT_BINARY_DIR}/ibrcConfig.cmake
    INSTALL_DESTINATION ${CMAKE_INSTALL_LIBDIR}/cmake/ibrc)
write_basic_package_version_file(
    ${CMAKE_CURRENT_BINARY_DIR}/ibrcConfigVersion.cmake
    VERSION ${PROJECT_VERSION}
    COMPATIBILITY SameMajorVersion)
install(
    FILES
        ${CMAKE_CURRENT_BINARY_DIR}/ibrcConfig.cmake
        ${CMAKE_CURRENT_BINARY_DIR}/ibrcConfigVersion.cmake
    DESTINATION ${CMAKE_INSTALL_LIBDIR}/cmake/ibrc)

if(IBRC_BUILD_TESTS)
    enable_testing()
    add_executable(
        ibrc_tests
        tests/test_main.cpp
        tests/test_psn.cpp
        tests/test_headers.cpp
        tests/test_packet.cpp
        tests/test_qp_send.cpp
        tests/test_qp_retry.cpp
        tests/test_qp_read_atomic.cpp)
    target_link_libraries(ibrc_tests PRIVATE ibrc::ibrc)
    target_compile_options(
        ibrc_tests
        PRIVATE
            -Wall
            -Wextra
            -Wconversion
            -Werror)
    add_test(NAME ibrc_tests COMMAND ibrc_tests)
endif()

if(IBRC_BUILD_EXAMPLES)
    add_executable(ibrc_example examples/rc_pingpong.cpp)
    target_link_libraries(ibrc_example PRIVATE ibrc::ibrc)
    target_compile_options(
        ibrc_example
        PRIVATE
            -Wall
            -Wextra
            -Wconversion
            -Werror)
endif()
