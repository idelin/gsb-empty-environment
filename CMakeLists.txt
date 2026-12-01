cmake_minimum_required(VERSION 3.16)

project(nvme_tcp_pdu_decoder VERSION 1.0.0 LANGUAGES CXX)

set(CMAKE_CXX_EXTENSIONS OFF)

add_library(nvme_tcp_pdu INTERFACE)
add_library(nvme_tcp::pdu ALIAS nvme_tcp_pdu)
set_target_properties(nvme_tcp_pdu PROPERTIES EXPORT_NAME pdu)

target_compile_features(nvme_tcp_pdu INTERFACE cxx_std_17)
target_include_directories(
    nvme_tcp_pdu
    INTERFACE
        $<BUILD_INTERFACE:${CMAKE_CURRENT_SOURCE_DIR}/include>
        $<INSTALL_INTERFACE:include>)

if(CMAKE_CXX_COMPILER_ID MATCHES "GNU|Clang")
    target_compile_options(
        nvme_tcp_pdu
        INTERFACE
            -Wall
            -Wextra
            -Wconversion
            -Werror)
endif()

include(CTest)
include(CMakePackageConfigHelpers)

if(BUILD_TESTING)
    add_executable(nvme_tcp_pdu_tests tests/pdu_decoder_test.cpp)
    target_link_libraries(nvme_tcp_pdu_tests PRIVATE nvme_tcp::pdu)
    add_test(NAME nvme_tcp_pdu_tests COMMAND nvme_tcp_pdu_tests)
endif()

install(
    TARGETS nvme_tcp_pdu
    EXPORT nvme_tcp_pdu_targets
    INCLUDES DESTINATION include)
install(DIRECTORY include/ DESTINATION include)
configure_package_config_file(
    cmake/nvme_tcp_pduConfig.cmake.in
    "${CMAKE_CURRENT_BINARY_DIR}/nvme_tcp_pduConfig.cmake"
    INSTALL_DESTINATION lib/cmake/nvme_tcp_pdu)
write_basic_package_version_file(
    "${CMAKE_CURRENT_BINARY_DIR}/nvme_tcp_pduConfigVersion.cmake"
    VERSION ${PROJECT_VERSION}
    COMPATIBILITY SameMajorVersion)
install(
    FILES
        "${CMAKE_CURRENT_BINARY_DIR}/nvme_tcp_pduConfig.cmake"
        "${CMAKE_CURRENT_BINARY_DIR}/nvme_tcp_pduConfigVersion.cmake"
    DESTINATION lib/cmake/nvme_tcp_pdu)
install(
    EXPORT nvme_tcp_pdu_targets
    NAMESPACE nvme_tcp::
    DESTINATION lib/cmake/nvme_tcp_pdu)
