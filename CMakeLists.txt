cmake_minimum_required(VERSION 3.16)

project(ftrace_audit VERSION 0.1.0 LANGUAGES CXX)

add_library(ftrace_audit STATIC src/ftrace_audit.cpp)
add_library(ftrace_audit::ftrace_audit ALIAS ftrace_audit)

target_compile_features(ftrace_audit PUBLIC cxx_std_17)
target_include_directories(
    ftrace_audit
    PUBLIC
        $<BUILD_INTERFACE:${CMAKE_CURRENT_SOURCE_DIR}/include>
        $<INSTALL_INTERFACE:include>)
set_target_properties(
    ftrace_audit
    PROPERTIES
        CXX_EXTENSIONS OFF
        POSITION_INDEPENDENT_CODE ON)

function(ftrace_audit_enable_warnings target)
    if(MSVC)
        target_compile_options(${target} PRIVATE /W4 /WX)
    else()
        target_compile_options(
            ${target}
            PRIVATE
                -Wall
                -Wextra
                -Wconversion
                -Werror)
    endif()
endfunction()

ftrace_audit_enable_warnings(ftrace_audit)

include(CTest)
if(BUILD_TESTING)
    add_executable(ftrace_audit_tests tests/ftrace_audit_test.cpp)
    target_link_libraries(ftrace_audit_tests PRIVATE ftrace_audit)
    set_target_properties(ftrace_audit_tests PROPERTIES CXX_EXTENSIONS OFF)
    ftrace_audit_enable_warnings(ftrace_audit_tests)
    add_test(NAME ftrace_audit_tests COMMAND ftrace_audit_tests)
endif()

include(GNUInstallDirs)
install(
    TARGETS ftrace_audit
    ARCHIVE DESTINATION ${CMAKE_INSTALL_LIBDIR})
install(
    DIRECTORY include/
    DESTINATION ${CMAKE_INSTALL_INCLUDEDIR})
