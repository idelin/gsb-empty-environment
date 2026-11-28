cmake_minimum_required(VERSION 3.16)

project(virtio_packed_virtqueue VERSION 1.0.0 LANGUAGES CXX)

add_library(virtio_packed INTERFACE)
add_library(virtio::packed ALIAS virtio_packed)

target_include_directories(
    virtio_packed
    INTERFACE
        $<BUILD_INTERFACE:${CMAKE_CURRENT_SOURCE_DIR}/include>
        $<INSTALL_INTERFACE:include>)
target_compile_features(virtio_packed INTERFACE cxx_std_17)

if(NOT MSVC)
    target_compile_options(
        virtio_packed
        INTERFACE
            -Wall
            -Wextra
            -Wconversion
            -Werror)
endif()

include(CTest)
if(BUILD_TESTING)
    add_executable(packed_virtqueue_tests tests/packed_virtqueue_tests.cpp)
    target_link_libraries(packed_virtqueue_tests PRIVATE virtio::packed)
    add_test(NAME packed_virtqueue_tests COMMAND packed_virtqueue_tests)
endif()

include(GNUInstallDirs)
install(
    TARGETS virtio_packed
    EXPORT virtio_packed_targets
    INCLUDES DESTINATION ${CMAKE_INSTALL_INCLUDEDIR})
install(
    DIRECTORY include/
    DESTINATION ${CMAKE_INSTALL_INCLUDEDIR})
install(
    EXPORT virtio_packed_targets
    NAMESPACE virtio::
    DESTINATION ${CMAKE_INSTALL_LIBDIR}/cmake/virtio_packed)
