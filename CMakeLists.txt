cmake_minimum_required(VERSION 3.16)
project(ps_dd1e38f2cc VERSION 1.0.0 LANGUAGES CXX)

option(SCTP_BUILD_TESTS "Build the SCTP core acceptance tests" ON)

add_library(sctp_core INTERFACE)
add_library(sctp::core ALIAS sctp_core)
target_compile_features(sctp_core INTERFACE cxx_std_17)
target_include_directories(
    sctp_core
    INTERFACE
        $<BUILD_INTERFACE:${CMAKE_CURRENT_SOURCE_DIR}/include>
        $<BUILD_INTERFACE:${CMAKE_CURRENT_SOURCE_DIR}>
        $<INSTALL_INTERFACE:include>)

if(SCTP_BUILD_TESTS)
    enable_testing()
    add_executable(sctp_core_tests tests/test_sctp_core.cpp)
    target_link_libraries(sctp_core_tests PRIVATE sctp::core)
    target_compile_options(
        sctp_core_tests
        PRIVATE -Wall -Wextra -Wconversion -Werror)
    add_test(NAME sctp_core_tests COMMAND sctp_core_tests)
endif()

include(GNUInstallDirs)
install(
    TARGETS sctp_core
    EXPORT sctp_coreTargets)
install(
    DIRECTORY include/
    DESTINATION ${CMAKE_INSTALL_INCLUDEDIR})
install(
    EXPORT sctp_coreTargets
    FILE sctp_coreConfig.cmake
    DESTINATION ${CMAKE_INSTALL_LIBDIR}/cmake/sctp_core)
