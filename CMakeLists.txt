cmake_minimum_required(VERSION 3.16)

if(APPLE)
    if(NOT CMAKE_AR AND EXISTS "/Library/Developer/CommandLineTools/usr/bin/ar")
        set(CMAKE_AR "/Library/Developer/CommandLineTools/usr/bin/ar"
            CACHE FILEPATH "Archiver" FORCE)
    endif()
    if(NOT CMAKE_RANLIB AND EXISTS "/Library/Developer/CommandLineTools/usr/bin/ranlib")
        set(CMAKE_RANLIB "/Library/Developer/CommandLineTools/usr/bin/ranlib"
            CACHE FILEPATH "Ranlib" FORCE)
    endif()
endif()

project(bfd_guard VERSION 1.0.0 LANGUAGES CXX)

set(CMAKE_CXX_STANDARD 17)
set(CMAKE_CXX_STANDARD_REQUIRED ON)
set(CMAKE_CXX_EXTENSIONS OFF)

if(NOT CMAKE_BUILD_TYPE AND NOT CMAKE_CONFIGURATION_TYPES)
    set(CMAKE_BUILD_TYPE Release CACHE STRING "Build type" FORCE)
endif()

add_library(bfd_guard STATIC
    src/bfd_guard.cpp
)

add_library(bfd_guard::bfd_guard ALIAS bfd_guard)

target_include_directories(bfd_guard PUBLIC
    $<BUILD_INTERFACE:${CMAKE_CURRENT_SOURCE_DIR}/include>
    $<INSTALL_INTERFACE:include>
)

target_compile_features(bfd_guard PUBLIC cxx_std_17)

if(CMAKE_CXX_COMPILER_ID MATCHES "Clang|GNU")
    target_compile_options(bfd_guard PRIVATE -Wall -Wextra -Wpedantic)
endif()

option(BFD_GUARD_BUILD_TESTS "Build BFD Guard unit tests" ON)

if(BFD_GUARD_BUILD_TESTS)
    enable_testing()

    add_executable(bfd_guard_tests
        tests/test_bfd_guard.cpp
    )

    target_link_libraries(bfd_guard_tests PRIVATE bfd_guard::bfd_guard)
    target_compile_features(bfd_guard_tests PRIVATE cxx_std_17)

    if(CMAKE_CXX_COMPILER_ID MATCHES "Clang|GNU")
        target_compile_options(bfd_guard_tests PRIVATE -Wall -Wextra -Wpedantic)
    endif()

    add_test(NAME bfd_guard_unit_tests
        COMMAND bfd_guard_tests
    )
endif()

include(GNUInstallDirs)
include(CMakePackageConfigHelpers)

install(TARGETS bfd_guard EXPORT bfd_guardTargets
    ARCHIVE DESTINATION ${CMAKE_INSTALL_LIBDIR}
)
install(DIRECTORY include/bfd_guard
    DESTINATION ${CMAKE_INSTALL_INCLUDEDIR}
)

install(EXPORT bfd_guardTargets
    FILE bfd_guardTargets.cmake
    NAMESPACE bfd_guard::
    DESTINATION ${CMAKE_INSTALL_LIBDIR}/cmake/bfd_guard
)

configure_package_config_file(
    "${CMAKE_CURRENT_SOURCE_DIR}/cmake/bfd_guardConfig.cmake.in"
    "${CMAKE_CURRENT_BINARY_DIR}/bfd_guardConfig.cmake"
    INSTALL_DESTINATION ${CMAKE_INSTALL_LIBDIR}/cmake/bfd_guard
)

write_basic_package_version_file(
    "${CMAKE_CURRENT_BINARY_DIR}/bfd_guardConfigVersion.cmake"
    VERSION ${PROJECT_VERSION}
    COMPATIBILITY SameMajorVersion
)

install(FILES
    "${CMAKE_CURRENT_BINARY_DIR}/bfd_guardConfig.cmake"
    "${CMAKE_CURRENT_BINARY_DIR}/bfd_guardConfigVersion.cmake"
    DESTINATION ${CMAKE_INSTALL_LIBDIR}/cmake/bfd_guard
)
