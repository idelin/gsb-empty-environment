cmake_minimum_required(VERSION 3.16)

project(te_integrity
    VERSION 1.0.0
    DESCRIPTION "AIX Trusted Execution TSD integrity adjudication library"
    LANGUAGES CXX)

option(TEI_BUILD_TESTS "Build the self-contained unit tests" ON)
option(TEI_WARNINGS_AS_ERRORS "Treat compiler warnings as errors" OFF)

find_package(Threads REQUIRED)

add_library(te_integrity
    src/common.cpp
    src/sha256.cpp
    src/policy.cpp
    src/path_guard.cpp
    src/tsd.cpp
    src/file_inspector.cpp
    src/adjudicator.cpp)

add_library(te_integrity::te_integrity ALIAS te_integrity)

target_compile_features(te_integrity PUBLIC cxx_std_17)
target_link_libraries(te_integrity PUBLIC Threads::Threads)
target_include_directories(te_integrity
    PUBLIC
        $<BUILD_INTERFACE:${CMAKE_CURRENT_SOURCE_DIR}/include>
        $<INSTALL_INTERFACE:include>)

if(MSVC)
    target_compile_options(te_integrity PRIVATE /W4)
else()
    target_compile_options(te_integrity PRIVATE -Wall -Wextra -Wpedantic)
endif()

if(TEI_WARNINGS_AS_ERRORS)
    if(MSVC)
        target_compile_options(te_integrity PRIVATE /WX)
    else()
        target_compile_options(te_integrity PRIVATE -Werror)
    endif()
endif()

include(GNUInstallDirs)
include(CMakePackageConfigHelpers)

install(TARGETS te_integrity
    EXPORT te_integrityTargets
    ARCHIVE DESTINATION ${CMAKE_INSTALL_LIBDIR}
    LIBRARY DESTINATION ${CMAKE_INSTALL_LIBDIR}
    RUNTIME DESTINATION ${CMAKE_INSTALL_BINDIR})

install(DIRECTORY include/
    DESTINATION ${CMAKE_INSTALL_INCLUDEDIR})

install(EXPORT te_integrityTargets
    NAMESPACE te_integrity::
    DESTINATION ${CMAKE_INSTALL_LIBDIR}/cmake/te_integrity)

configure_package_config_file(
    cmake/te_integrityConfig.cmake.in
    ${CMAKE_CURRENT_BINARY_DIR}/te_integrityConfig.cmake
    INSTALL_DESTINATION ${CMAKE_INSTALL_LIBDIR}/cmake/te_integrity)

write_basic_package_version_file(
    ${CMAKE_CURRENT_BINARY_DIR}/te_integrityConfigVersion.cmake
    VERSION ${PROJECT_VERSION}
    COMPATIBILITY SameMajorVersion)

install(FILES
    ${CMAKE_CURRENT_BINARY_DIR}/te_integrityConfig.cmake
    ${CMAKE_CURRENT_BINARY_DIR}/te_integrityConfigVersion.cmake
    DESTINATION ${CMAKE_INSTALL_LIBDIR}/cmake/te_integrity)

if(TEI_BUILD_TESTS)
    enable_testing()

    add_executable(te_integrity_tests
        tests/test_te_integrity.cpp)

    target_link_libraries(te_integrity_tests PRIVATE te_integrity::te_integrity)

    if(MSVC)
        target_compile_options(te_integrity_tests PRIVATE /W4)
    else()
        target_compile_options(te_integrity_tests PRIVATE -Wall -Wextra -Wpedantic)
    endif()

    add_test(NAME te_integrity_tests COMMAND te_integrity_tests)
endif()
