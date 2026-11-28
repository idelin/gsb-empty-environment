cmake_minimum_required(VERSION 3.16)

project(mptcp_dss_reassembly
    VERSION 1.0.0
    DESCRIPTION "Zero-dependency C++17 MPTCP v1 (RFC 8684) DSS mapping and reassembly library"
    LANGUAGES CXX)

include(GNUInstallDirs)
set(CMAKE_CXX_STANDARD 17)
set(CMAKE_CXX_STANDARD_REQUIRED ON)
set(CMAKE_CXX_EXTENSIONS OFF)

option(MPTCP_BUILD_TESTS "Build the unit and integration tests" ON)
option(MPTCP_BUILD_EXAMPLES "Build the example programs" ON)

add_library(mptcp
    src/control.cpp
    src/dss.cpp
    src/reassembly.cpp
    src/receiver.cpp
    src/sender.cpp)
add_library(mptcp::mptcp ALIAS mptcp)

target_compile_features(mptcp PUBLIC cxx_std_17)
set_target_properties(mptcp PROPERTIES CXX_EXTENSIONS OFF)
target_include_directories(mptcp
    PUBLIC
        $<BUILD_INTERFACE:${CMAKE_CURRENT_SOURCE_DIR}/include>
        $<INSTALL_INTERFACE:${CMAKE_INSTALL_INCLUDEDIR}>)

set(MPTCP_STRICT_WARNINGS -Wall -Wextra -Wconversion -Werror)
if(MSVC)
    set(MPTCP_STRICT_WARNINGS /W4 /WX)
endif()

target_compile_options(mptcp PRIVATE ${MPTCP_STRICT_WARNINGS})

if(MPTCP_BUILD_TESTS)
    enable_testing()
    add_subdirectory(tests)
endif()

if(MPTCP_BUILD_EXAMPLES)
    add_executable(mptcp_proxy_demo examples/proxy_demo.cpp)
    target_link_libraries(mptcp_proxy_demo PRIVATE mptcp::mptcp)
    target_compile_options(mptcp_proxy_demo PRIVATE ${MPTCP_STRICT_WARNINGS})
endif()

install(TARGETS mptcp
    EXPORT mptcpTargets
    ARCHIVE DESTINATION ${CMAKE_INSTALL_LIBDIR}
    LIBRARY DESTINATION ${CMAKE_INSTALL_LIBDIR}
    RUNTIME DESTINATION ${CMAKE_INSTALL_BINDIR})
install(DIRECTORY include/ DESTINATION ${CMAKE_INSTALL_INCLUDEDIR})
install(EXPORT mptcpTargets
    FILE mptcpTargets.cmake
    NAMESPACE mptcp::
    DESTINATION ${CMAKE_INSTALL_LIBDIR}/cmake/mptcp)
