cmake_minimum_required(VERSION 3.16)
project(cake_gateway VERSION 1.0.0 LANGUAGES CXX)

set(CMAKE_CXX_STANDARD 17)
set(CMAKE_CXX_STANDARD_REQUIRED ON)
set(CMAKE_CXX_EXTENSIONS OFF)

add_library(cake_gateway STATIC
    src/cake_gateway.cpp
)
add_library(cake::gateway ALIAS cake_gateway)
set_target_properties(cake_gateway PROPERTIES EXPORT_NAME gateway)

target_include_directories(cake_gateway
    PUBLIC
        $<BUILD_INTERFACE:${CMAKE_CURRENT_SOURCE_DIR}/include>
        $<INSTALL_INTERFACE:include>
)
target_compile_features(cake_gateway PUBLIC cxx_std_17)

if(CMAKE_CXX_COMPILER_ID MATCHES "GNU|Clang")
    target_compile_options(cake_gateway PRIVATE
        -Wall
        -Wextra
        -Wconversion
        -Werror
    )
endif()

include(CTest)
if(BUILD_TESTING)
    add_executable(cake_gateway_tests
        tests/test_cake_gateway.cpp
    )
    target_link_libraries(cake_gateway_tests PRIVATE cake_gateway)

    if(CMAKE_CXX_COMPILER_ID MATCHES "GNU|Clang")
        target_compile_options(cake_gateway_tests PRIVATE
            -Wall
            -Wextra
            -Wconversion
            -Werror
        )
    endif()

    add_test(NAME cake_gateway_tests COMMAND cake_gateway_tests)
endif()

include(GNUInstallDirs)
include(CMakePackageConfigHelpers)

set(CAKE_GATEWAY_CMAKE_INSTALL_DIR
    ${CMAKE_INSTALL_LIBDIR}/cmake/cake_gateway
)

install(TARGETS cake_gateway
    EXPORT cake_gateway_targets
    ARCHIVE DESTINATION ${CMAKE_INSTALL_LIBDIR}
    INCLUDES DESTINATION ${CMAKE_INSTALL_INCLUDEDIR}
)
install(FILES include/cake_gateway.hpp
    DESTINATION ${CMAKE_INSTALL_INCLUDEDIR}
)
install(EXPORT cake_gateway_targets
    FILE cake_gateway_targets.cmake
    NAMESPACE cake::
    DESTINATION ${CAKE_GATEWAY_CMAKE_INSTALL_DIR}
)

configure_package_config_file(
    cmake/cake_gatewayConfig.cmake.in
    ${CMAKE_CURRENT_BINARY_DIR}/cake_gatewayConfig.cmake
    INSTALL_DESTINATION ${CAKE_GATEWAY_CMAKE_INSTALL_DIR}
)
write_basic_package_version_file(
    ${CMAKE_CURRENT_BINARY_DIR}/cake_gatewayConfigVersion.cmake
    VERSION ${PROJECT_VERSION}
    COMPATIBILITY SameMajorVersion
)
install(FILES
    ${CMAKE_CURRENT_BINARY_DIR}/cake_gatewayConfig.cmake
    ${CMAKE_CURRENT_BINARY_DIR}/cake_gatewayConfigVersion.cmake
    DESTINATION ${CAKE_GATEWAY_CMAKE_INSTALL_DIR}
)
