cmake_minimum_required(VERSION 3.16)
project(sdn_dataplane VERSION 1.0.0 LANGUAGES CXX)

include(GNUInstallDirs)
include(CMakePackageConfigHelpers)

set(CMAKE_CXX_STANDARD 17)
set(CMAKE_CXX_STANDARD_REQUIRED ON)
set(CMAKE_CXX_EXTENSIONS OFF)

add_library(sdn_dataplane STATIC src/dataplane.cpp)
add_library(sdn::dataplane ALIAS sdn_dataplane)
set_target_properties(sdn_dataplane PROPERTIES EXPORT_NAME dataplane)
target_include_directories(
    sdn_dataplane
    PUBLIC
        $<BUILD_INTERFACE:${CMAKE_CURRENT_SOURCE_DIR}/include>
        $<INSTALL_INTERFACE:${CMAKE_INSTALL_INCLUDEDIR}>)
target_compile_features(sdn_dataplane PUBLIC cxx_std_17)

if(MSVC)
    target_compile_options(sdn_dataplane PRIVATE /W4 /WX /permissive-)
else()
    target_compile_options(
        sdn_dataplane
        PRIVATE -Wall -Wextra -Wconversion -Werror)
endif()

option(SDN_BUILD_TESTS "Build the dataplane unit tests" ON)
if(SDN_BUILD_TESTS)
    enable_testing()
    add_executable(sdn_dataplane_tests tests/dataplane_test.cpp)
    target_link_libraries(sdn_dataplane_tests PRIVATE sdn::dataplane)
    if(MSVC)
        target_compile_options(sdn_dataplane_tests PRIVATE /W4 /WX /permissive-)
    else()
        target_compile_options(
            sdn_dataplane_tests
            PRIVATE -Wall -Wextra -Wconversion -Werror)
    endif()
    add_test(NAME sdn_dataplane_tests COMMAND sdn_dataplane_tests)
endif()

install(
    TARGETS sdn_dataplane
    EXPORT sdnDataplaneTargets
    ARCHIVE DESTINATION ${CMAKE_INSTALL_LIBDIR}
    LIBRARY DESTINATION ${CMAKE_INSTALL_LIBDIR}
    RUNTIME DESTINATION ${CMAKE_INSTALL_BINDIR})
install(
    DIRECTORY include/
    DESTINATION ${CMAKE_INSTALL_INCLUDEDIR})
install(
    EXPORT sdnDataplaneTargets
    FILE sdnDataplaneTargets.cmake
    NAMESPACE sdn::
    DESTINATION ${CMAKE_INSTALL_LIBDIR}/cmake/sdn_dataplane)

configure_package_config_file(
    cmake/sdnDataplaneConfig.cmake.in
    ${CMAKE_CURRENT_BINARY_DIR}/sdnDataplaneConfig.cmake
    INSTALL_DESTINATION ${CMAKE_INSTALL_LIBDIR}/cmake/sdn_dataplane)
write_basic_package_version_file(
    ${CMAKE_CURRENT_BINARY_DIR}/sdnDataplaneConfigVersion.cmake
    VERSION ${PROJECT_VERSION}
    COMPATIBILITY SameMajorVersion)
install(
    FILES
        ${CMAKE_CURRENT_BINARY_DIR}/sdnDataplaneConfig.cmake
        ${CMAKE_CURRENT_BINARY_DIR}/sdnDataplaneConfigVersion.cmake
    DESTINATION ${CMAKE_INSTALL_LIBDIR}/cmake/sdn_dataplane)
