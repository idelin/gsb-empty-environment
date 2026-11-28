cmake_minimum_required(VERSION 3.16)
project(w29_67b90853d3 CXX)

set(CMAKE_CXX_STANDARD 17)
set(CMAKE_CXX_STANDARD_REQUIRED ON)
set(CMAKE_CXX_EXTENSIONS OFF)

option(SEV_SNP_AUDIT_BUILD_TESTS "Build SEV-SNP audit unit tests" ON)

add_library(sev_snp_audit STATIC
    src/sev_snp_audit.cpp
)
add_library(sev_snp_audit::sev_snp_audit ALIAS sev_snp_audit)

target_include_directories(sev_snp_audit
    PUBLIC
        $<BUILD_INTERFACE:${CMAKE_CURRENT_SOURCE_DIR}/include>
        $<INSTALL_INTERFACE:include>
)

target_compile_options(sev_snp_audit
    PRIVATE
        -Wall
        -Wextra
        -Wconversion
        -Wsign-conversion
        -Werror
)

include(GNUInstallDirs)

install(
    TARGETS sev_snp_audit
    EXPORT sev_snp_audit_targets
    ARCHIVE DESTINATION ${CMAKE_INSTALL_LIBDIR}
)

install(
    DIRECTORY include/
    DESTINATION ${CMAKE_INSTALL_INCLUDEDIR}
)

install(
    EXPORT sev_snp_audit_targets
    NAMESPACE sev_snp_audit::
    DESTINATION ${CMAKE_INSTALL_LIBDIR}/cmake/sev_snp_audit
)

if(SEV_SNP_AUDIT_BUILD_TESTS)
    enable_testing()
    add_executable(sev_snp_audit_tests
        tests/sev_snp_audit_tests.cpp
    )
    target_link_libraries(sev_snp_audit_tests
        PRIVATE
            sev_snp_audit::sev_snp_audit
    )
    target_compile_options(sev_snp_audit_tests
        PRIVATE
            -Wall
            -Wextra
            -Wconversion
            -Wsign-conversion
            -Werror
    )
    add_test(NAME sev_snp_audit_tests COMMAND sev_snp_audit_tests)
endif()
