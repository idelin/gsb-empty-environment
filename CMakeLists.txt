cmake_minimum_required(VERSION 3.16)

project(isis_security VERSION 1.0.0 LANGUAGES CXX)

option(ISIS_SECURITY_BUILD_TESTS "Build the IS-IS security unit tests" ON)

include(GNUInstallDirs)

add_library(isis_security
    src/crypto.cpp
    src/key_chain.cpp
    src/pdu.cpp
    src/sequence.cpp
    src/verifier.cpp
)
add_library(isis::security ALIAS isis_security)

target_compile_features(isis_security PUBLIC cxx_std_17)
set_target_properties(isis_security PROPERTIES
    CXX_STANDARD 17
    CXX_STANDARD_REQUIRED YES
    CXX_EXTENSIONS NO
    EXPORT_NAME security
)
target_include_directories(isis_security
    PUBLIC
        $<BUILD_INTERFACE:${CMAKE_CURRENT_SOURCE_DIR}/include>
        $<INSTALL_INTERFACE:${CMAKE_INSTALL_INCLUDEDIR}>
)

if(MSVC)
    target_compile_options(isis_security PRIVATE /W4 /permissive-)
else()
    target_compile_options(isis_security PRIVATE -Wall -Wextra -Wpedantic)
endif()

install(TARGETS isis_security
    EXPORT isis_security_targets
    ARCHIVE DESTINATION ${CMAKE_INSTALL_LIBDIR}
)
install(DIRECTORY include/ DESTINATION ${CMAKE_INSTALL_INCLUDEDIR})
include(CMakePackageConfigHelpers)
configure_package_config_file(
    cmake/isis_securityConfig.cmake.in
    ${CMAKE_CURRENT_BINARY_DIR}/isis_securityConfig.cmake
    INSTALL_DESTINATION ${CMAKE_INSTALL_LIBDIR}/cmake/isis_security
)
write_basic_package_version_file(
    ${CMAKE_CURRENT_BINARY_DIR}/isis_securityConfigVersion.cmake
    VERSION ${PROJECT_VERSION}
    COMPATIBILITY SameMajorVersion
)
install(EXPORT isis_security_targets
    NAMESPACE isis::
    DESTINATION ${CMAKE_INSTALL_LIBDIR}/cmake/isis_security
)
install(FILES
    ${CMAKE_CURRENT_BINARY_DIR}/isis_securityConfig.cmake
    ${CMAKE_CURRENT_BINARY_DIR}/isis_securityConfigVersion.cmake
    DESTINATION ${CMAKE_INSTALL_LIBDIR}/cmake/isis_security
)

include(CTest)
if(BUILD_TESTING AND ISIS_SECURITY_BUILD_TESTS)
    add_executable(isis_security_tests
        tests/security_tests.cpp
    )
    target_link_libraries(isis_security_tests PRIVATE isis_security)
    target_compile_features(isis_security_tests PRIVATE cxx_std_17)
    set_target_properties(isis_security_tests PROPERTIES
        CXX_STANDARD 17
        CXX_STANDARD_REQUIRED YES
        CXX_EXTENSIONS NO
    )
    if(MSVC)
        target_compile_options(isis_security_tests PRIVATE /W4 /permissive-)
    else()
        target_compile_options(isis_security_tests PRIVATE -Wall -Wextra -Wpedantic)
    endif()
    add_test(NAME isis_security_tests COMMAND isis_security_tests)
endif()
