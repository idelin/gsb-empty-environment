cmake_minimum_required(VERSION 3.16)

project(apfs_audit VERSION 1.0.0 LANGUAGES CXX)

add_library(apfs_audit STATIC
    src/apfs_audit.cpp
    include/apfs_audit/apfs_audit.h
)
add_library(apfs_audit::apfs_audit ALIAS apfs_audit)

target_compile_features(apfs_audit PUBLIC cxx_std_17)
set_target_properties(apfs_audit PROPERTIES CXX_EXTENSIONS OFF)
target_include_directories(apfs_audit
    PUBLIC
        $<BUILD_INTERFACE:${CMAKE_CURRENT_SOURCE_DIR}/include>
        $<INSTALL_INTERFACE:include>
)

add_library(apfs_audit_warnings INTERFACE)
if(MSVC)
    target_compile_options(apfs_audit_warnings INTERFACE /W4 /WX)
else()
    target_compile_options(apfs_audit_warnings INTERFACE
        -Wall
        -Wextra
        -Wconversion
        -Werror
    )
endif()
target_link_libraries(apfs_audit PRIVATE apfs_audit_warnings)

include(CTest)
if(BUILD_TESTING)
    add_executable(apfs_audit_tests tests/apfs_audit_tests.cpp)
    set_target_properties(apfs_audit_tests PROPERTIES CXX_EXTENSIONS OFF)
    target_link_libraries(apfs_audit_tests
        PRIVATE
            apfs_audit
            apfs_audit_warnings
    )
    add_test(NAME apfs_audit_tests COMMAND apfs_audit_tests)
endif()

include(GNUInstallDirs)
install(TARGETS apfs_audit
    ARCHIVE DESTINATION ${CMAKE_INSTALL_LIBDIR}
)
install(DIRECTORY include/
    DESTINATION ${CMAKE_INSTALL_INCLUDEDIR}
)
