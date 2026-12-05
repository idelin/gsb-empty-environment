cmake_minimum_required(VERSION 3.16)
project(ocfs2_audit LANGUAGES CXX)

set(CMAKE_CXX_STANDARD 17)
set(CMAKE_CXX_STANDARD_REQUIRED ON)
set(CMAKE_CXX_EXTENSIONS OFF)

add_library(ocfs2_audit STATIC
    src/ocfs2_audit.cpp
)
target_include_directories(ocfs2_audit
    PUBLIC
        $<BUILD_INTERFACE:${CMAKE_CURRENT_SOURCE_DIR}/include>
        $<INSTALL_INTERFACE:include>
)
target_compile_features(ocfs2_audit PUBLIC cxx_std_17)
if(CMAKE_CXX_COMPILER_ID MATCHES "Clang|GNU")
    target_compile_options(ocfs2_audit PRIVATE -Wall -Wextra)
endif()

include(GNUInstallDirs)
install(TARGETS ocfs2_audit
    ARCHIVE DESTINATION ${CMAKE_INSTALL_LIBDIR}
)
install(DIRECTORY include/
    DESTINATION ${CMAKE_INSTALL_INCLUDEDIR}
)

enable_testing()

add_executable(ocfs2_audit_tests
    tests/test_ocfs2_audit.cpp
)
target_link_libraries(ocfs2_audit_tests PRIVATE ocfs2_audit)
if(CMAKE_CXX_COMPILER_ID MATCHES "Clang|GNU")
    target_compile_options(ocfs2_audit_tests PRIVATE -Wall -Wextra)
endif()

add_test(NAME ocfs2_audit_tests COMMAND ocfs2_audit_tests)
