cmake_minimum_required(VERSION 3.16)

project(lnk_audit VERSION 1.0.0 LANGUAGES CXX)

set(CMAKE_CXX_STANDARD 17)
set(CMAKE_CXX_STANDARD_REQUIRED ON)
set(CMAKE_CXX_EXTENSIONS OFF)

if(EXISTS "/Library/Developer/CommandLineTools/usr/bin/ar")
    if(CMAKE_AR STREQUAL "/usr/bin/ar")
        set(CMAKE_AR "/Library/Developer/CommandLineTools/usr/bin/ar"
            CACHE FILEPATH "Archiver" FORCE)
    endif()
    if(CMAKE_RANLIB STREQUAL "/usr/bin/ranlib")
        set(CMAKE_RANLIB "/Library/Developer/CommandLineTools/usr/bin/ranlib"
            CACHE FILEPATH "Ranlib" FORCE)
    endif()
    if(CMAKE_LINKER STREQUAL "/usr/bin/ld")
        set(CMAKE_LINKER "/Library/Developer/CommandLineTools/usr/bin/ld"
            CACHE FILEPATH "Linker" FORCE)
    endif()
endif()

function(lnk_audit_enable_warnings target)
    if(MSVC)
        target_compile_options(${target} PRIVATE /W4 /WX /permissive-)
    else()
        target_compile_options(${target} PRIVATE
            -Wall
            -Wextra
            -Wconversion
            -Werror
        )
    endif()
endfunction()

add_library(lnk_audit STATIC src/lnk_audit.cpp)
add_library(lnk_audit::lnk_audit ALIAS lnk_audit)

target_include_directories(lnk_audit
    PUBLIC
        $<BUILD_INTERFACE:${CMAKE_CURRENT_SOURCE_DIR}/include>
        $<INSTALL_INTERFACE:include>
)

lnk_audit_enable_warnings(lnk_audit)

include(CTest)

if(BUILD_TESTING)
    add_executable(lnk_audit_tests tests/lnk_audit_tests.cpp)
    target_link_libraries(lnk_audit_tests PRIVATE lnk_audit::lnk_audit)
    lnk_audit_enable_warnings(lnk_audit_tests)
    add_test(NAME lnk_audit_tests COMMAND lnk_audit_tests)
endif()

include(GNUInstallDirs)
install(TARGETS lnk_audit
    ARCHIVE DESTINATION ${CMAKE_INSTALL_LIBDIR}
    LIBRARY DESTINATION ${CMAKE_INSTALL_LIBDIR}
    RUNTIME DESTINATION ${CMAKE_INSTALL_BINDIR}
)
install(DIRECTORY include/ DESTINATION ${CMAKE_INSTALL_INCLUDEDIR})
