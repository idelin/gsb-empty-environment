cmake_minimum_required(VERSION 3.16)
project(qnx6_audit LANGUAGES CXX)

option(QNX6_AUDIT_BUILD_TESTS "Build QNX6 audit unit tests" ON)

add_library(qnx6_audit STATIC
    src/qnx6_audit.cpp
)
add_library(qnx6::audit ALIAS qnx6_audit)

target_compile_features(qnx6_audit PUBLIC cxx_std_17)
set_target_properties(qnx6_audit PROPERTIES
    CXX_EXTENSIONS OFF
    POSITION_INDEPENDENT_CODE ON
)
target_include_directories(qnx6_audit
    PUBLIC
        $<BUILD_INTERFACE:${CMAKE_CURRENT_SOURCE_DIR}/include>
        $<INSTALL_INTERFACE:include>
)

if(CMAKE_CXX_COMPILER_ID MATCHES "Clang|GNU")
    target_compile_options(qnx6_audit PRIVATE -Wall -Wextra -Wpedantic)
endif()

include(GNUInstallDirs)
install(TARGETS qnx6_audit
    ARCHIVE DESTINATION ${CMAKE_INSTALL_LIBDIR}
    LIBRARY DESTINATION ${CMAKE_INSTALL_LIBDIR}
    RUNTIME DESTINATION ${CMAKE_INSTALL_BINDIR}
)
install(FILES include/qnx6_audit.hpp
    DESTINATION ${CMAKE_INSTALL_INCLUDEDIR}
)

if(QNX6_AUDIT_BUILD_TESTS)
    enable_testing()
    add_executable(qnx6_audit_tests
        tests/qnx6_audit_tests.cpp
    )
    set_target_properties(qnx6_audit_tests PROPERTIES CXX_EXTENSIONS OFF)
    target_link_libraries(qnx6_audit_tests PRIVATE qnx6::audit)
    if(CMAKE_CXX_COMPILER_ID MATCHES "Clang|GNU")
        target_compile_options(qnx6_audit_tests PRIVATE -Wall -Wextra -Wpedantic)
    endif()
    add_test(NAME qnx6_audit_tests COMMAND qnx6_audit_tests)
endif()
