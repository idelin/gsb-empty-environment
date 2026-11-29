cmake_minimum_required(VERSION 3.16)

if(APPLE AND NOT DEFINED CMAKE_AR)
    execute_process(
        COMMAND /usr/bin/ar --version
        RESULT_VARIABLE AXML_AUDIT_SYSTEM_AR_STATUS
        OUTPUT_QUIET
        ERROR_QUIET
    )
    if(NOT AXML_AUDIT_SYSTEM_AR_STATUS EQUAL 0)
        find_program(
            AXML_AUDIT_FALLBACK_AR
            NAMES ar llvm-ar
            HINTS
                /Library/Developer/CommandLineTools/usr/bin
                /opt/homebrew/opt/llvm/bin
        )
        if(AXML_AUDIT_FALLBACK_AR)
            set(CMAKE_AR "${AXML_AUDIT_FALLBACK_AR}" CACHE FILEPATH
                "Archiver selected because /usr/bin/ar is unavailable")
        endif()
        if(NOT DEFINED CMAKE_RANLIB)
            find_program(
                AXML_AUDIT_FALLBACK_RANLIB
                NAMES ranlib llvm-ranlib
                HINTS
                    /Library/Developer/CommandLineTools/usr/bin
                    /opt/homebrew/opt/llvm/bin
            )
            if(AXML_AUDIT_FALLBACK_RANLIB)
                set(CMAKE_RANLIB "${AXML_AUDIT_FALLBACK_RANLIB}" CACHE FILEPATH
                    "ranlib selected because /usr/bin/ranlib is unavailable")
            endif()
        endif()
    endif()
endif()

project(axml_audit LANGUAGES CXX)

set(CMAKE_CXX_STANDARD 17)
set(CMAKE_CXX_STANDARD_REQUIRED ON)
set(CMAKE_CXX_EXTENSIONS OFF)

add_library(axml_audit STATIC src/axml_audit.cpp)
target_include_directories(
    axml_audit
    PUBLIC
        $<BUILD_INTERFACE:${CMAKE_CURRENT_SOURCE_DIR}/include>
        $<INSTALL_INTERFACE:include>
)
target_compile_features(axml_audit PUBLIC cxx_std_17)

if(MSVC)
    target_compile_options(axml_audit PRIVATE /W4 /WX)
else()
    target_compile_options(
        axml_audit
        PRIVATE
            -Wall
            -Wextra
            -Wconversion
            -Werror
    )
endif()

include(CTest)
if(BUILD_TESTING)
    add_executable(axml_audit_tests tests/axml_audit_tests.cpp)
    target_link_libraries(axml_audit_tests PRIVATE axml_audit)
    target_compile_features(axml_audit_tests PRIVATE cxx_std_17)
    if(MSVC)
        target_compile_options(axml_audit_tests PRIVATE /W4 /WX)
    else()
        target_compile_options(
            axml_audit_tests
            PRIVATE
                -Wall
                -Wextra
                -Wconversion
                -Werror
        )
    endif()
    add_test(NAME axml_audit_tests COMMAND axml_audit_tests)
endif()
