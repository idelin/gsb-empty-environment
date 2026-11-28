cmake_minimum_required(VERSION 3.16)
project(flac_audit CXX)

set(CMAKE_CXX_STANDARD 17)
set(CMAKE_CXX_STANDARD_REQUIRED ON)
set(CMAKE_CXX_EXTENSIONS OFF)

add_library(flac_audit STATIC src/flac_audit.cpp)
add_library(flac_audit::flac_audit ALIAS flac_audit)

target_include_directories(
    flac_audit
    PUBLIC
        $<BUILD_INTERFACE:${CMAKE_CURRENT_SOURCE_DIR}/include>
        $<INSTALL_INTERFACE:include>
)

if(CMAKE_CXX_COMPILER_ID MATCHES "Clang|GNU")
    target_compile_options(
        flac_audit
        PRIVATE
            -Wall
            -Wextra
            -Wconversion
            -Werror
    )
endif()

include(CTest)
if(BUILD_TESTING)
    add_executable(flac_audit_tests tests/test_flac_audit.cpp)
    target_link_libraries(flac_audit_tests PRIVATE flac_audit::flac_audit)

    if(CMAKE_CXX_COMPILER_ID MATCHES "Clang|GNU")
        target_compile_options(
            flac_audit_tests
            PRIVATE
                -Wall
                -Wextra
                -Wconversion
                -Werror
        )
    endif()

    add_test(NAME flac_audit_tests COMMAND flac_audit_tests)
endif()

include(GNUInstallDirs)
install(
    TARGETS flac_audit
    EXPORT flac_auditTargets
    ARCHIVE DESTINATION ${CMAKE_INSTALL_LIBDIR}
)
install(
    DIRECTORY include/
    DESTINATION ${CMAKE_INSTALL_INCLUDEDIR}
)
install(
    EXPORT flac_auditTargets
    NAMESPACE flac_audit::
    DESTINATION ${CMAKE_INSTALL_LIBDIR}/cmake/flac_audit
)
