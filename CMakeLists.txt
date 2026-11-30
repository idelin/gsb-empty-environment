cmake_minimum_required(VERSION 3.16)
project(qcow2_backend VERSION 1.0.0 LANGUAGES CXX)

set(CMAKE_CXX_STANDARD 17)
set(CMAKE_CXX_STANDARD_REQUIRED ON)
set(CMAKE_CXX_EXTENSIONS OFF)

option(QCOW2_BUILD_TESTS "Build the QCOW2 test suite" ON)
option(QCOW2_ENABLE_SANITIZERS "Enable address and undefined-behavior sanitizers" OFF)

add_library(qcow2 STATIC src/qcow2.cpp)
add_library(qcow2::qcow2 ALIAS qcow2)
target_include_directories(qcow2 PUBLIC
    $<BUILD_INTERFACE:${CMAKE_CURRENT_SOURCE_DIR}/include>
    $<INSTALL_INTERFACE:include>)
target_compile_features(qcow2 PUBLIC cxx_std_17)
target_compile_options(qcow2 PRIVATE
    -Wall -Wextra -Wconversion -Werror)

if(QCOW2_ENABLE_SANITIZERS)
    target_compile_options(qcow2 PUBLIC -fsanitize=address,undefined -fno-omit-frame-pointer)
    target_link_options(qcow2 PUBLIC -fsanitize=address,undefined)
endif()

include(CTest)
if(BUILD_TESTING AND QCOW2_BUILD_TESTS)
    add_executable(qcow2_tests tests/qcow2_tests.cpp)
    target_link_libraries(qcow2_tests PRIVATE qcow2)
    target_compile_options(qcow2_tests PRIVATE
        -Wall -Wextra -Wconversion -Werror)
    add_test(NAME qcow2_tests COMMAND qcow2_tests)
endif()

include(GNUInstallDirs)
include(CMakePackageConfigHelpers)
install(TARGETS qcow2
    EXPORT qcow2Targets
    ARCHIVE DESTINATION ${CMAKE_INSTALL_LIBDIR})
install(DIRECTORY include/ DESTINATION ${CMAKE_INSTALL_INCLUDEDIR})
install(EXPORT qcow2Targets
    FILE qcow2Targets.cmake
    NAMESPACE qcow2::
    DESTINATION ${CMAKE_INSTALL_LIBDIR}/cmake/qcow2)
configure_package_config_file(
    cmake/qcow2Config.cmake.in
    ${CMAKE_CURRENT_BINARY_DIR}/qcow2Config.cmake
    INSTALL_DESTINATION ${CMAKE_INSTALL_LIBDIR}/cmake/qcow2)
write_basic_package_version_file(
    ${CMAKE_CURRENT_BINARY_DIR}/qcow2ConfigVersion.cmake
    VERSION ${PROJECT_VERSION}
    COMPATIBILITY SameMajorVersion)
install(FILES
    ${CMAKE_CURRENT_BINARY_DIR}/qcow2Config.cmake
    ${CMAKE_CURRENT_BINARY_DIR}/qcow2ConfigVersion.cmake
    DESTINATION ${CMAKE_INSTALL_LIBDIR}/cmake/qcow2)
