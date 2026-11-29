cmake_minimum_required(VERSION 3.16)
project(openssh_key_audit VERSION 1.0.0 LANGUAGES CXX)

set(CMAKE_CXX_STANDARD 17)
set(CMAKE_CXX_STANDARD_REQUIRED ON)
set(CMAKE_CXX_EXTENSIONS OFF)

add_library(openssh_key_audit STATIC
    src/openssh_key_audit.cpp
)
add_library(OpenSSH::KeyAudit ALIAS openssh_key_audit)

target_compile_features(openssh_key_audit PUBLIC cxx_std_17)
target_include_directories(openssh_key_audit
    PUBLIC
        $<BUILD_INTERFACE:${CMAKE_CURRENT_SOURCE_DIR}/include>
        $<INSTALL_INTERFACE:include>
)

if(MSVC)
    target_compile_options(openssh_key_audit PRIVATE /W4 /WX /permissive-)
else()
    target_compile_options(openssh_key_audit PRIVATE
        -Wall
        -Wextra
        -Wconversion
        -Werror
    )
endif()

include(CTest)
if(BUILD_TESTING)
    add_executable(openssh_key_audit_tests
        tests/test_openssh_key_audit.cpp
    )
    target_link_libraries(openssh_key_audit_tests PRIVATE openssh_key_audit)
    if(MSVC)
        target_compile_options(openssh_key_audit_tests PRIVATE
            /W4
            /WX
            /permissive-
        )
    else()
        target_compile_options(openssh_key_audit_tests PRIVATE
            -Wall
            -Wextra
            -Wconversion
            -Werror
        )
    endif()
    add_test(NAME openssh_key_audit_tests COMMAND openssh_key_audit_tests)
endif()

include(GNUInstallDirs)
install(TARGETS openssh_key_audit
    ARCHIVE DESTINATION ${CMAKE_INSTALL_LIBDIR}
)
install(DIRECTORY include/ DESTINATION ${CMAKE_INSTALL_INCLUDEDIR})
