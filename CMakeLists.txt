cmake_minimum_required(VERSION 3.16)
project(ps_e91ebbb332 VERSION 1.0.0 LANGUAGES CXX)

set(CMAKE_CXX_STANDARD 17)
set(CMAKE_CXX_STANDARD_REQUIRED ON)
set(CMAKE_CXX_EXTENSIONS OFF)

add_library(mptcp INTERFACE)
add_library(mptcp::mptcp ALIAS mptcp)
target_include_directories(
    mptcp
    INTERFACE
        $<BUILD_INTERFACE:${CMAKE_CURRENT_SOURCE_DIR}/include>
        $<INSTALL_INTERFACE:include>)
target_compile_features(mptcp INTERFACE cxx_std_17)

if(MSVC)
    target_compile_options(mptcp INTERFACE /W4 /WX)
else()
    target_compile_options(
        mptcp
        INTERFACE
            -Wall
            -Wextra
            -Wconversion
            -Werror)
endif()

include(CTest)
if(BUILD_TESTING)
    add_executable(mptcp_tests tests/test_mptcp.cpp)
    target_link_libraries(mptcp_tests PRIVATE mptcp::mptcp)
    add_test(NAME mptcp_tests COMMAND mptcp_tests)
endif()

include(GNUInstallDirs)
include(CMakePackageConfigHelpers)
install(TARGETS mptcp EXPORT mptcpTargets)
install(
    DIRECTORY include/
    DESTINATION ${CMAKE_INSTALL_INCLUDEDIR})
configure_package_config_file(
    cmake/mptcpConfig.cmake.in
    ${CMAKE_CURRENT_BINARY_DIR}/mptcpConfig.cmake
    INSTALL_DESTINATION ${CMAKE_INSTALL_LIBDIR}/cmake/mptcp)
write_basic_package_version_file(
    ${CMAKE_CURRENT_BINARY_DIR}/mptcpConfigVersion.cmake
    VERSION ${PROJECT_VERSION}
    COMPATIBILITY SameMajorVersion)
install(
    EXPORT mptcpTargets
    NAMESPACE mptcp::
    DESTINATION ${CMAKE_INSTALL_LIBDIR}/cmake/mptcp)
install(
    FILES
        ${CMAKE_CURRENT_BINARY_DIR}/mptcpConfig.cmake
        ${CMAKE_CURRENT_BINARY_DIR}/mptcpConfigVersion.cmake
    DESTINATION ${CMAKE_INSTALL_LIBDIR}/cmake/mptcp)
