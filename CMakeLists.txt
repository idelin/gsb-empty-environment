cmake_minimum_required(VERSION 3.16)
project(xfs_ag_allocator VERSION 1.0.0 LANGUAGES CXX)

set(CMAKE_CXX_STANDARD 17)
set(CMAKE_CXX_STANDARD_REQUIRED ON)
set(CMAKE_CXX_EXTENSIONS OFF)

add_library(xfs_ag_allocator
    src/xfs_ag_allocator.cpp
)
add_library(xfs_ag::allocator ALIAS xfs_ag_allocator)
set_target_properties(xfs_ag_allocator PROPERTIES EXPORT_NAME allocator)

target_include_directories(xfs_ag_allocator
    PUBLIC
        $<BUILD_INTERFACE:${CMAKE_CURRENT_SOURCE_DIR}/include>
        $<INSTALL_INTERFACE:include>
)
target_compile_features(xfs_ag_allocator PUBLIC cxx_std_17)
target_compile_options(xfs_ag_allocator
    PRIVATE
        -Wall
        -Wextra
        -Wconversion
        -Werror
)

include(CTest)
if(BUILD_TESTING)
    add_executable(xfs_ag_allocator_tests
        tests/test_allocator.cpp
    )
    target_link_libraries(xfs_ag_allocator_tests PRIVATE xfs_ag_allocator)
    target_compile_options(xfs_ag_allocator_tests
        PRIVATE
            -Wall
            -Wextra
            -Wconversion
            -Werror
    )
    add_test(NAME xfs_ag_allocator_tests COMMAND xfs_ag_allocator_tests)
endif()

include(GNUInstallDirs)
include(CMakePackageConfigHelpers)

configure_package_config_file(
    cmake/xfs_ag_allocatorConfig.cmake.in
    ${CMAKE_CURRENT_BINARY_DIR}/xfs_ag_allocatorConfig.cmake
    INSTALL_DESTINATION ${CMAKE_INSTALL_LIBDIR}/cmake/xfs_ag_allocator
)
write_basic_package_version_file(
    ${CMAKE_CURRENT_BINARY_DIR}/xfs_ag_allocatorConfigVersion.cmake
    VERSION ${PROJECT_VERSION}
    COMPATIBILITY SameMajorVersion
)

install(TARGETS xfs_ag_allocator
    EXPORT xfs_ag_allocatorTargets
    ARCHIVE DESTINATION ${CMAKE_INSTALL_LIBDIR}
    LIBRARY DESTINATION ${CMAKE_INSTALL_LIBDIR}
    RUNTIME DESTINATION ${CMAKE_INSTALL_BINDIR}
)
install(FILES include/xfs_ag_allocator.hpp
    DESTINATION ${CMAKE_INSTALL_INCLUDEDIR}
)
install(EXPORT xfs_ag_allocatorTargets
    FILE xfs_ag_allocatorTargets.cmake
    NAMESPACE xfs_ag::
    DESTINATION ${CMAKE_INSTALL_LIBDIR}/cmake/xfs_ag_allocator
)
install(FILES
    ${CMAKE_CURRENT_BINARY_DIR}/xfs_ag_allocatorConfig.cmake
    ${CMAKE_CURRENT_BINARY_DIR}/xfs_ag_allocatorConfigVersion.cmake
    DESTINATION ${CMAKE_INSTALL_LIBDIR}/cmake/xfs_ag_allocator
)
