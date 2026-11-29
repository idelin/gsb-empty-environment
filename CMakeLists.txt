cmake_minimum_required(VERSION 3.16)

project(vdev_audit LANGUAGES CXX)

set(CMAKE_CXX_STANDARD 17)
set(CMAKE_CXX_STANDARD_REQUIRED ON)
set(CMAKE_CXX_EXTENSIONS OFF)

# Respect the compiler's selected binutils. This matters on macOS hosts where
# /usr/bin/ar delegates to xcode-select even when a working toolchain exists.
if(CMAKE_CXX_COMPILER)
    execute_process(
        COMMAND ${CMAKE_CXX_COMPILER} --print-prog-name=ar
        OUTPUT_VARIABLE VDEV_AUDIT_AR
        OUTPUT_STRIP_TRAILING_WHITESPACE
        RESULT_VARIABLE VDEV_AUDIT_AR_RESULT
        ERROR_QUIET
    )
    if(VDEV_AUDIT_AR_RESULT EQUAL 0 AND EXISTS "${VDEV_AUDIT_AR}")
        set(CMAKE_AR "${VDEV_AUDIT_AR}" CACHE FILEPATH "archiver" FORCE)
    endif()
    execute_process(
        COMMAND ${CMAKE_CXX_COMPILER} --print-prog-name=ranlib
        OUTPUT_VARIABLE VDEV_AUDIT_RANLIB
        OUTPUT_STRIP_TRAILING_WHITESPACE
        RESULT_VARIABLE VDEV_AUDIT_RANLIB_RESULT
        ERROR_QUIET
    )
    if(VDEV_AUDIT_RANLIB_RESULT EQUAL 0 AND EXISTS "${VDEV_AUDIT_RANLIB}")
        set(CMAKE_RANLIB "${VDEV_AUDIT_RANLIB}" CACHE FILEPATH "ranlib" FORCE)
    endif()
endif()

add_library(vdev_audit STATIC
    src/checksum.cpp
    src/vdev_audit.cpp
)
add_library(vdev_audit::vdev_audit ALIAS vdev_audit)

target_include_directories(vdev_audit
    PUBLIC
        $<BUILD_INTERFACE:${CMAKE_CURRENT_SOURCE_DIR}/include>
        $<INSTALL_INTERFACE:include>
    PRIVATE
        ${CMAKE_CURRENT_SOURCE_DIR}/src
)

target_compile_options(vdev_audit PRIVATE
    -Wall
    -Wextra
    -Wconversion
    -Werror
)

include(GNUInstallDirs)
install(TARGETS vdev_audit
    ARCHIVE DESTINATION ${CMAKE_INSTALL_LIBDIR}
)
install(FILES include/vdev_audit.h
    DESTINATION ${CMAKE_INSTALL_INCLUDEDIR}
)

option(VDEV_AUDIT_BUILD_TESTS "Build the vdev audit unit tests" ON)

if(VDEV_AUDIT_BUILD_TESTS)
    enable_testing()
    add_executable(vdev_audit_tests
        tests/test_vdev_audit.cpp
    )
    target_link_libraries(vdev_audit_tests PRIVATE vdev_audit)
    target_compile_options(vdev_audit_tests PRIVATE
        -Wall
        -Wextra
        -Wconversion
        -Werror
    )
    add_test(NAME vdev_audit_tests COMMAND vdev_audit_tests)
endif()
