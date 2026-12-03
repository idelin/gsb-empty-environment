cmake_minimum_required(VERSION 3.16)
project(ps_f24e2c77d5 VERSION 1.0.0 LANGUAGES CXX)

set(CMAKE_CXX_STANDARD 17)
set(CMAKE_CXX_STANDARD_REQUIRED ON)
set(CMAKE_CXX_EXTENSIONS OFF)

add_library(vhost_blk INTERFACE)
add_library(vhost_blk::vhost_blk ALIAS vhost_blk)
target_compile_features(vhost_blk INTERFACE cxx_std_17)
target_include_directories(
    vhost_blk
    INTERFACE
        $<BUILD_INTERFACE:${CMAKE_CURRENT_SOURCE_DIR}/include>
        $<INSTALL_INTERFACE:include>
)
target_compile_options(
    vhost_blk
    INTERFACE
        -Wall
        -Wextra
        -Wconversion
        -Werror
)

find_package(Threads REQUIRED)
target_link_libraries(vhost_blk INTERFACE Threads::Threads)

include(CTest)
if(BUILD_TESTING)
    add_executable(vhost_blk_tests tests/vhost_blk_tests.cpp)
    target_link_libraries(vhost_blk_tests PRIVATE vhost_blk::vhost_blk)
    add_test(NAME vhost_blk_tests COMMAND vhost_blk_tests)
    set_tests_properties(vhost_blk_tests PROPERTIES TIMEOUT 120)
endif()

include(GNUInstallDirs)
install(TARGETS vhost_blk EXPORT vhost_blkTargets)
install(DIRECTORY include/ DESTINATION ${CMAKE_INSTALL_INCLUDEDIR})
include(CMakePackageConfigHelpers)
configure_package_config_file(
    cmake/vhost_blkConfig.cmake.in
    ${CMAKE_CURRENT_BINARY_DIR}/vhost_blkConfig.cmake
    INSTALL_DESTINATION ${CMAKE_INSTALL_LIBDIR}/cmake/vhost_blk
)
write_basic_package_version_file(
    ${CMAKE_CURRENT_BINARY_DIR}/vhost_blkConfigVersion.cmake
    VERSION ${PROJECT_VERSION}
    COMPATIBILITY SameMajorVersion
)
install(
    EXPORT vhost_blkTargets
    NAMESPACE vhost_blk::
    DESTINATION ${CMAKE_INSTALL_LIBDIR}/cmake/vhost_blk
)
install(
    FILES
        ${CMAKE_CURRENT_BINARY_DIR}/vhost_blkConfig.cmake
        ${CMAKE_CURRENT_BINARY_DIR}/vhost_blkConfigVersion.cmake
    DESTINATION ${CMAKE_INSTALL_LIBDIR}/cmake/vhost_blk
)
