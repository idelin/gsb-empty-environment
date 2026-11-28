cmake_minimum_required(VERSION 3.16)

project(pgp_security_gateway VERSION 1.0.0 LANGUAGES CXX)

# In minimal macOS sandboxes /usr/bin/ar may be an xcrun shim. Prefer the
# actual Command Line Tools binary when it is present.
if(APPLE AND EXISTS "/Library/Developer/CommandLineTools/usr/bin/ar")
    if(CMAKE_AR STREQUAL "/usr/bin/ar" OR CMAKE_AR STREQUAL "ar")
        set(CMAKE_AR "/Library/Developer/CommandLineTools/usr/bin/ar"
            CACHE FILEPATH "Archiver" FORCE)
    endif()
    if(CMAKE_RANLIB STREQUAL "/usr/bin/ranlib" OR CMAKE_RANLIB STREQUAL "ranlib")
        set(CMAKE_RANLIB "/Library/Developer/CommandLineTools/usr/bin/ranlib"
            CACHE FILEPATH "Archive indexer" FORCE)
    endif()
endif()

set(CMAKE_CXX_STANDARD 17)
set(CMAKE_CXX_STANDARD_REQUIRED ON)
set(CMAKE_CXX_EXTENSIONS OFF)

add_library(pgp_security STATIC
    src/audit.cpp
    src/crypto.cpp
    src/error.cpp
    src/keyring.cpp
    src/packet.cpp
)
add_library(pgp::security ALIAS pgp_security)

target_include_directories(pgp_security
    PUBLIC
        $<BUILD_INTERFACE:${CMAKE_CURRENT_SOURCE_DIR}/include>
        $<INSTALL_INTERFACE:include>
)
target_compile_features(pgp_security PUBLIC cxx_std_17)
set_target_properties(pgp_security PROPERTIES EXPORT_NAME security)

if(MSVC)
    target_compile_options(pgp_security PRIVATE /W4 /WX /permissive-)
else()
    target_compile_options(pgp_security PRIVATE
        -Wall
        -Wextra
        -Wconversion
        -Werror
    )
endif()

include(CTest)

if(BUILD_TESTING)
    foreach(test_name
            test_crypto
            test_packet
            test_audit
            test_keyring)
        add_executable(${test_name} tests/${test_name}.cpp)
        target_link_libraries(${test_name} PRIVATE pgp_security)
        if(NOT MSVC)
            target_compile_options(${test_name} PRIVATE
                -Wall
                -Wextra
                -Wconversion
                -Werror
            )
        endif()
        add_test(NAME ${test_name} COMMAND ${test_name})
    endforeach()
endif()

include(GNUInstallDirs)
include(CMakePackageConfigHelpers)
install(TARGETS pgp_security
    EXPORT pgp_securityTargets
    ARCHIVE DESTINATION ${CMAKE_INSTALL_LIBDIR}
)
install(DIRECTORY include/ DESTINATION ${CMAKE_INSTALL_INCLUDEDIR})
install(EXPORT pgp_securityTargets
    FILE pgp_securityTargets.cmake
    NAMESPACE pgp::
    DESTINATION ${CMAKE_INSTALL_LIBDIR}/cmake/pgp_security
)
configure_package_config_file(
    cmake/pgp_securityConfig.cmake.in
    ${CMAKE_CURRENT_BINARY_DIR}/pgp_securityConfig.cmake
    INSTALL_DESTINATION ${CMAKE_INSTALL_LIBDIR}/cmake/pgp_security
)
write_basic_package_version_file(
    ${CMAKE_CURRENT_BINARY_DIR}/pgp_securityConfigVersion.cmake
    VERSION ${PROJECT_VERSION}
    COMPATIBILITY SameMajorVersion
)
install(FILES
    ${CMAKE_CURRENT_BINARY_DIR}/pgp_securityConfig.cmake
    ${CMAKE_CURRENT_BINARY_DIR}/pgp_securityConfigVersion.cmake
    DESTINATION ${CMAKE_INSTALL_LIBDIR}/cmake/pgp_security
)
