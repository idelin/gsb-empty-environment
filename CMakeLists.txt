cmake_minimum_required(VERSION 3.16)
project(lnk_audit LANGUAGES CXX)

set(CMAKE_CXX_STANDARD 17)
set(CMAKE_CXX_STANDARD_REQUIRED ON)
set(CMAKE_CXX_EXTENSIONS OFF)

if(APPLE AND CMAKE_AR STREQUAL "/usr/bin/ar" AND
   EXISTS "/Library/Developer/CommandLineTools/usr/bin/ar")
    execute_process(
        COMMAND "/usr/bin/ar" --version
        RESULT_VARIABLE LNK_AUDIT_SYSTEM_AR_STATUS
        OUTPUT_QUIET
        ERROR_QUIET
    )
    if(NOT LNK_AUDIT_SYSTEM_AR_STATUS EQUAL 0)
        set(CMAKE_AR
            "/Library/Developer/CommandLineTools/usr/bin/ar"
            CACHE FILEPATH "CommandLineTools archiver" FORCE)
        set(CMAKE_RANLIB
            "/Library/Developer/CommandLineTools/usr/bin/ranlib"
            CACHE FILEPATH "CommandLineTools ranlib" FORCE)
    endif()
endif()

add_library(lnk_audit STATIC src/lnk_audit.cpp)
add_library(lnk_audit::lnk_audit ALIAS lnk_audit)
target_include_directories(
    lnk_audit
    PUBLIC
        $<BUILD_INTERFACE:${CMAKE_CURRENT_SOURCE_DIR}/include>
        $<INSTALL_INTERFACE:include>
)
target_compile_features(lnk_audit PUBLIC cxx_std_17)
set_target_properties(lnk_audit PROPERTIES POSITION_INDEPENDENT_CODE ON)

if(MSVC)
    target_compile_options(lnk_audit PRIVATE /W4 /WX /permissive-)
else()
    target_compile_options(
        lnk_audit
        PRIVATE
            -Wall
            -Wextra
            -Wconversion
            -Werror
    )
endif()

include(CTest)
if(BUILD_TESTING)
    add_executable(lnk_audit_tests tests/lnk_audit_tests.cpp)
    target_link_libraries(lnk_audit_tests PRIVATE lnk_audit)
    if(MSVC)
        target_compile_options(lnk_audit_tests PRIVATE /W4 /WX /permissive-)
    else()
        target_compile_options(
            lnk_audit_tests
            PRIVATE
                -Wall
                -Wextra
                -Wconversion
                -Werror
        )
    endif()
    add_test(NAME lnk_audit_tests COMMAND lnk_audit_tests)
endif()

include(GNUInstallDirs)
install(
    TARGETS lnk_audit
    EXPORT lnk_auditTargets
    ARCHIVE DESTINATION ${CMAKE_INSTALL_LIBDIR}
)
install(DIRECTORY include/ DESTINATION ${CMAKE_INSTALL_INCLUDEDIR})
install(
    EXPORT lnk_auditTargets
    FILE lnk_auditTargets.cmake
    NAMESPACE lnk_audit::
    DESTINATION ${CMAKE_INSTALL_LIBDIR}/cmake/lnk_audit
)
