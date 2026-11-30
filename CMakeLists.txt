cmake_minimum_required(VERSION 3.16)
project(w01_1b4bd729b5 CXX)

set(CMAKE_CXX_STANDARD 17)
set(CMAKE_CXX_STANDARD_REQUIRED ON)
set(CMAKE_CXX_EXTENSIONS OFF)

# Some macOS environments expose /usr/bin/ar as an xcode-select shim while
# the actual Command Line Tools archiver is installed but not selected.
if(APPLE AND EXISTS "/Library/Developer/CommandLineTools/usr/bin/ar")
    set(CMAKE_AR "/Library/Developer/CommandLineTools/usr/bin/ar")
    set(CMAKE_RANLIB "/Library/Developer/CommandLineTools/usr/bin/ranlib")
endif()

add_library(ebpf_xdp_verifier STATIC src/xdp_verifier.cpp)
add_library(ebpf::xdp_verifier ALIAS ebpf_xdp_verifier)
set_target_properties(ebpf_xdp_verifier PROPERTIES EXPORT_NAME xdp_verifier)
target_include_directories(
    ebpf_xdp_verifier
    PUBLIC
        $<BUILD_INTERFACE:${CMAKE_CURRENT_SOURCE_DIR}/include>
        $<INSTALL_INTERFACE:include>)
target_compile_features(ebpf_xdp_verifier PUBLIC cxx_std_17)

if(CMAKE_CXX_COMPILER_ID MATCHES "Clang|GNU")
    target_compile_options(
        ebpf_xdp_verifier
        PRIVATE -Wall -Wextra -Wconversion -Werror)
endif()

enable_testing()
add_executable(xdp_verifier_tests tests/xdp_verifier_tests.cpp)
target_link_libraries(xdp_verifier_tests PRIVATE ebpf::xdp_verifier)
if(CMAKE_CXX_COMPILER_ID MATCHES "Clang|GNU")
    target_compile_options(
        xdp_verifier_tests
        PRIVATE -Wall -Wextra -Wconversion -Werror)
endif()
add_test(NAME xdp_verifier_tests COMMAND xdp_verifier_tests)

include(GNUInstallDirs)
install(
    TARGETS ebpf_xdp_verifier
    EXPORT ebpf_xdp_verifier_targets
    ARCHIVE DESTINATION ${CMAKE_INSTALL_LIBDIR})
install(DIRECTORY include/ DESTINATION ${CMAKE_INSTALL_INCLUDEDIR})
install(
    EXPORT ebpf_xdp_verifier_targets
    FILE ebpf_xdp_verifier_targets.cmake
    NAMESPACE ebpf::
    DESTINATION ${CMAKE_INSTALL_LIBDIR}/cmake/ebpf_xdp_verifier)
