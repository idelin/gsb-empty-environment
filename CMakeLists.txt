cmake_minimum_required(VERSION 3.16)
project(oci_layer_vfs VERSION 1.0.0 LANGUAGES CXX)

set(CMAKE_CXX_STANDARD 17)
set(CMAKE_CXX_STANDARD_REQUIRED ON)
set(CMAKE_CXX_EXTENSIONS OFF)

add_library(oci_vfs src/oci_vfs.cpp)
add_library(oci_vfs::oci_vfs ALIAS oci_vfs)
target_compile_features(oci_vfs PUBLIC cxx_std_17)
target_include_directories(
    oci_vfs
    PUBLIC
        $<BUILD_INTERFACE:${CMAKE_CURRENT_SOURCE_DIR}/include>
        $<INSTALL_INTERFACE:include>
)
target_compile_options(
    oci_vfs
    PRIVATE
        -Wall
        -Wextra
        -Wconversion
        -Werror
)

include(CTest)
include(CMakePackageConfigHelpers)
configure_package_config_file(
    cmake/oci_vfsConfig.cmake.in
    "${CMAKE_CURRENT_BINARY_DIR}/oci_vfsConfig.cmake"
    INSTALL_DESTINATION lib/cmake/oci_vfs
)
write_basic_package_version_file(
    "${CMAKE_CURRENT_BINARY_DIR}/oci_vfsConfigVersion.cmake"
    VERSION ${PROJECT_VERSION}
    COMPATIBILITY SameMajorVersion
)

if(BUILD_TESTING)
    add_executable(oci_vfs_tests tests/test_oci_vfs.cpp)
    target_link_libraries(oci_vfs_tests PRIVATE oci_vfs::oci_vfs)
    target_compile_options(
        oci_vfs_tests
        PRIVATE
            -Wall
            -Wextra
            -Wconversion
            -Werror
    )
    add_test(NAME oci_vfs_tests COMMAND oci_vfs_tests)
endif()

install(TARGETS oci_vfs EXPORT oci_vfsTargets)
install(
    EXPORT oci_vfsTargets
    NAMESPACE oci_vfs::
    DESTINATION lib/cmake/oci_vfs
)
install(
    FILES
        "${CMAKE_CURRENT_BINARY_DIR}/oci_vfsConfig.cmake"
        "${CMAKE_CURRENT_BINARY_DIR}/oci_vfsConfigVersion.cmake"
    DESTINATION lib/cmake/oci_vfs
)
install(DIRECTORY include/ DESTINATION include)
