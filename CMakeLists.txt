cmake_minimum_required(VERSION 3.16)

project(keyring_audit VERSION 1.0.0 LANGUAGES CXX)

add_library(keyring_audit STATIC src/keyring_audit.cpp)
add_library(keyring_audit::keyring_audit ALIAS keyring_audit)

target_include_directories(
    keyring_audit
    PUBLIC
        $<BUILD_INTERFACE:${CMAKE_CURRENT_SOURCE_DIR}/include>
        $<INSTALL_INTERFACE:include>
)
target_compile_features(keyring_audit PUBLIC cxx_std_17)
set_target_properties(keyring_audit PROPERTIES CXX_EXTENSIONS OFF)

if(CMAKE_CXX_COMPILER_ID MATCHES "Clang|GNU")
    target_compile_options(
        keyring_audit
        PRIVATE
            -Wall
            -Wextra
            -Wconversion
            -Werror
    )
elseif(MSVC)
    target_compile_options(keyring_audit PRIVATE /W4 /WX)
endif()

include(CTest)
if(BUILD_TESTING)
    add_executable(keyring_audit_tests tests/keyring_audit_tests.cpp)
    target_link_libraries(keyring_audit_tests PRIVATE keyring_audit::keyring_audit)
    target_compile_features(keyring_audit_tests PRIVATE cxx_std_17)
    set_target_properties(keyring_audit_tests PROPERTIES CXX_EXTENSIONS OFF)
    if(CMAKE_CXX_COMPILER_ID MATCHES "Clang|GNU")
        target_compile_options(
            keyring_audit_tests
            PRIVATE
                -Wall
                -Wextra
                -Wconversion
                -Werror
        )
    elseif(MSVC)
        target_compile_options(keyring_audit_tests PRIVATE /W4 /WX)
    endif()
    add_test(NAME keyring_audit_tests COMMAND keyring_audit_tests)
endif()

include(GNUInstallDirs)
install(
    TARGETS keyring_audit
    EXPORT keyring_auditTargets
    ARCHIVE DESTINATION ${CMAKE_INSTALL_LIBDIR}
    LIBRARY DESTINATION ${CMAKE_INSTALL_LIBDIR}
    RUNTIME DESTINATION ${CMAKE_INSTALL_BINDIR}
)
install(FILES include/keyring_audit.hpp DESTINATION ${CMAKE_INSTALL_INCLUDEDIR})
install(
    EXPORT keyring_auditTargets
    NAMESPACE keyring_audit::
    DESTINATION ${CMAKE_INSTALL_LIBDIR}/cmake/keyring_audit
)
