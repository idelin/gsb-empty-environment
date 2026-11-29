cmake_minimum_required(VERSION 3.16)

project(armv8_vmsa_audit VERSION 1.0.0 LANGUAGES CXX)

set(CMAKE_CXX_STANDARD 17)
set(CMAKE_CXX_STANDARD_REQUIRED ON)
set(CMAKE_CXX_EXTENSIONS OFF)

if(APPLE)
    execute_process(
        COMMAND "${CMAKE_AR}" --version
        RESULT_VARIABLE _vmsa_ar_status
        OUTPUT_QUIET
        ERROR_QUIET
    )
    if(NOT _vmsa_ar_status EQUAL 0)
        find_program(_vmsa_ar_fallback
            NAMES ar
            PATHS
                "/Library/Developer/CommandLineTools/usr/bin"
                "/Applications/Xcode.app/Contents/Developer/Toolchains/XcodeDefault.xctoolchain/usr/bin"
            NO_DEFAULT_PATH
        )
        find_program(_vmsa_ranlib_fallback
            NAMES ranlib
            PATHS
                "/Library/Developer/CommandLineTools/usr/bin"
                "/Applications/Xcode.app/Contents/Developer/Toolchains/XcodeDefault.xctoolchain/usr/bin"
            NO_DEFAULT_PATH
        )
        if(_vmsa_ar_fallback)
            set(CMAKE_AR "${_vmsa_ar_fallback}" CACHE FILEPATH "Archiver" FORCE)
        endif()
        if(_vmsa_ranlib_fallback)
            set(CMAKE_RANLIB "${_vmsa_ranlib_fallback}" CACHE FILEPATH "Ranlib" FORCE)
        endif()
    endif()
endif()

add_library(armv8_vmsa_audit STATIC
    src/armv8_vmsa_audit.cpp
)
add_library(armv8::vmsa_audit ALIAS armv8_vmsa_audit)

target_include_directories(armv8_vmsa_audit
    PUBLIC
        $<BUILD_INTERFACE:${CMAKE_CURRENT_SOURCE_DIR}/include>
        $<INSTALL_INTERFACE:include>
)
target_compile_features(armv8_vmsa_audit PUBLIC cxx_std_17)

if(MSVC)
    target_compile_options(armv8_vmsa_audit PRIVATE /W4 /WX)
else()
    target_compile_options(armv8_vmsa_audit PRIVATE
        -Wall
        -Wextra
        -Wconversion
        -Werror
    )
endif()

include(CTest)

if(BUILD_TESTING)
    add_executable(armv8_vmsa_audit_tests
        tests/test_armv8_vmsa_audit.cpp
    )
    target_link_libraries(armv8_vmsa_audit_tests PRIVATE armv8_vmsa_audit)
    target_compile_features(armv8_vmsa_audit_tests PRIVATE cxx_std_17)
    if(MSVC)
        target_compile_options(armv8_vmsa_audit_tests PRIVATE /W4 /WX)
    else()
        target_compile_options(armv8_vmsa_audit_tests PRIVATE
            -Wall
            -Wextra
            -Wconversion
            -Werror
        )
    endif()

    add_test(NAME armv8_vmsa_audit_tests COMMAND armv8_vmsa_audit_tests)
endif()
