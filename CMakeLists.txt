cmake_minimum_required(VERSION 3.16)
project(pcie_ecam VERSION 1.0.0 LANGUAGES CXX)

set(CMAKE_CXX_STANDARD 17)
set(CMAKE_CXX_STANDARD_REQUIRED ON)
set(CMAKE_CXX_EXTENSIONS OFF)

add_library(pcie_ecam STATIC src/pcie_ecam.cpp)
add_library(pcie_ecam::pcie_ecam ALIAS pcie_ecam)
target_include_directories(pcie_ecam
    PUBLIC
        $<BUILD_INTERFACE:${CMAKE_CURRENT_SOURCE_DIR}/include>
        $<INSTALL_INTERFACE:include>)
target_compile_features(pcie_ecam PUBLIC cxx_std_17)

if(CMAKE_CXX_COMPILER_ID MATCHES "GNU|Clang")
    set(PCIE_ECAM_WARNINGS -Wall -Wextra -Wconversion -Werror)
elseif(MSVC)
    set(PCIE_ECAM_WARNINGS /W4 /WX)
else()
    set(PCIE_ECAM_WARNINGS "")
endif()

target_compile_options(pcie_ecam PRIVATE ${PCIE_ECAM_WARNINGS})

include(GNUInstallDirs)
install(TARGETS pcie_ecam ARCHIVE DESTINATION ${CMAKE_INSTALL_LIBDIR})
install(DIRECTORY include/ DESTINATION ${CMAKE_INSTALL_INCLUDEDIR})

option(PCIE_ECAM_BUILD_TESTS "Build pcie_ecam unit tests" ON)

if(PCIE_ECAM_BUILD_TESTS)
    enable_testing()
    add_executable(pcie_ecam_tests tests/test_ecam.cpp)
    target_link_libraries(pcie_ecam_tests PRIVATE pcie_ecam)
    target_compile_options(pcie_ecam_tests PRIVATE ${PCIE_ECAM_WARNINGS})
    add_test(NAME pcie_ecam_tests COMMAND pcie_ecam_tests)
endif()
