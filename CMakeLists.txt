cmake_minimum_required(VERSION 3.16)
project(android_boot_audit CXX)

set(CMAKE_CXX_STANDARD 17)
set(CMAKE_CXX_STANDARD_REQUIRED ON)
set(CMAKE_CXX_EXTENSIONS OFF)

if(APPLE AND CMAKE_AR)
    execute_process(
        COMMAND "${CMAKE_AR}" --version
        RESULT_VARIABLE _android_boot_audit_ar_status
        OUTPUT_QUIET
        ERROR_QUIET)
    if(NOT _android_boot_audit_ar_status EQUAL 0)
        find_program(
            _android_boot_audit_clt_ar
            NAMES ar
            PATHS
                /Library/Developer/CommandLineTools/usr/bin
                /Applications/Xcode.app/Contents/Developer/Toolchains/XcodeDefault.xctoolchain/usr/bin
            NO_DEFAULT_PATH)
        find_program(
            _android_boot_audit_clt_ranlib
            NAMES ranlib
            PATHS
                /Library/Developer/CommandLineTools/usr/bin
                /Applications/Xcode.app/Contents/Developer/Toolchains/XcodeDefault.xctoolchain/usr/bin
            NO_DEFAULT_PATH)
        if(_android_boot_audit_clt_ar AND _android_boot_audit_clt_ranlib)
            set(CMAKE_AR "${_android_boot_audit_clt_ar}"
                CACHE FILEPATH "Static library archiver" FORCE)
            set(CMAKE_RANLIB "${_android_boot_audit_clt_ranlib}"
                CACHE FILEPATH "Static library indexer" FORCE)
            set(CMAKE_CXX_ARCHIVE_CREATE
                "\"${_android_boot_audit_clt_ar}\" qc <TARGET> <OBJECTS>")
            set(CMAKE_CXX_ARCHIVE_APPEND
                "\"${_android_boot_audit_clt_ar}\" r <TARGET> <OBJECTS>")
            set(CMAKE_CXX_ARCHIVE_FINISH
                "\"${_android_boot_audit_clt_ranlib}\" <TARGET>")
        endif()
    endif()
endif()

add_library(android_boot_audit STATIC src/audit.cpp)
add_library(android_boot_audit::android_boot_audit ALIAS android_boot_audit)
target_include_directories(
    android_boot_audit
    PUBLIC
        $<BUILD_INTERFACE:${CMAKE_CURRENT_SOURCE_DIR}/include>
        $<INSTALL_INTERFACE:include>)
target_compile_options(
    android_boot_audit
    PRIVATE
        -Wall
        -Wextra
        -Wconversion
        -Werror)

include(CTest)
if(BUILD_TESTING)
    add_executable(android_boot_audit_tests tests/audit_tests.cpp)
    target_link_libraries(android_boot_audit_tests PRIVATE android_boot_audit)
    target_compile_options(
        android_boot_audit_tests
        PRIVATE
            -Wall
            -Wextra
            -Wconversion
            -Werror)
    add_test(NAME android_boot_audit_tests COMMAND android_boot_audit_tests)
endif()

include(GNUInstallDirs)
install(TARGETS android_boot_audit
        ARCHIVE DESTINATION ${CMAKE_INSTALL_LIBDIR})
install(DIRECTORY include/ DESTINATION ${CMAKE_INSTALL_INCLUDEDIR})
