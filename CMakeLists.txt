cmake_minimum_required(VERSION 3.16)

project(smb311_guard VERSION 1.0.0 LANGUAGES CXX)

set(CMAKE_CXX_STANDARD 17)
set(CMAKE_CXX_STANDARD_REQUIRED ON)
set(CMAKE_CXX_EXTENSIONS OFF)

if(APPLE AND CMAKE_AR STREQUAL "/usr/bin/ar")
    execute_process(
        COMMAND "${CMAKE_AR}" --version
        RESULT_VARIABLE SMB311_AR_STATUS
        OUTPUT_QUIET
        ERROR_QUIET
    )
    if(NOT SMB311_AR_STATUS EQUAL 0)
        find_program(SMB311_CLT_AR
            NAMES ar
            PATHS /Library/Developer/CommandLineTools/usr/bin
            NO_DEFAULT_PATH
        )
        find_program(SMB311_CLT_RANLIB
            NAMES ranlib
            PATHS /Library/Developer/CommandLineTools/usr/bin
            NO_DEFAULT_PATH
        )
        if(SMB311_CLT_AR AND SMB311_CLT_RANLIB)
            set(CMAKE_AR "${SMB311_CLT_AR}" CACHE FILEPATH
                "Archiver for the SMB 3.1.1 guard library" FORCE)
            set(CMAKE_RANLIB "${SMB311_CLT_RANLIB}" CACHE FILEPATH
                "Ranlib for the SMB 3.1.1 guard library" FORCE)
        endif()
    endif()
endif()

add_library(smb311_guard
    src/bytes.cpp
    src/engine.cpp
    src/frame.cpp
    src/negotiate.cpp
    src/preauth.cpp
    src/sha512.cpp
    src/transform.cpp
)
add_library(smb311_guard::smb311_guard ALIAS smb311_guard)
set_target_properties(smb311_guard PROPERTIES POSITION_INDEPENDENT_CODE ON)

target_include_directories(smb311_guard
    PUBLIC
        $<BUILD_INTERFACE:${CMAKE_CURRENT_SOURCE_DIR}/include>
        $<INSTALL_INTERFACE:include>
)
target_compile_features(smb311_guard PUBLIC cxx_std_17)

if(MSVC)
    target_compile_options(smb311_guard PRIVATE /W4 /WX)
else()
    target_compile_options(smb311_guard PRIVATE
        -Wall -Wextra -Wconversion -Werror
    )
endif()

option(SMB311_GUARD_BUILD_TESTS "Build the SMB 3.1.1 guard tests" ON)
if(SMB311_GUARD_BUILD_TESTS)
    enable_testing()
    add_executable(smb311_guard_tests tests/smb311_tests.cpp)
    target_link_libraries(smb311_guard_tests PRIVATE smb311_guard)
    target_compile_features(smb311_guard_tests PRIVATE cxx_std_17)
    if(MSVC)
        target_compile_options(smb311_guard_tests PRIVATE /W4 /WX)
    else()
        target_compile_options(smb311_guard_tests PRIVATE
            -Wall -Wextra -Wconversion -Werror
        )
    endif()
    add_test(NAME smb311_guard_tests COMMAND smb311_guard_tests)
endif()

include(GNUInstallDirs)
install(TARGETS smb311_guard
    EXPORT smb311_guardTargets
    ARCHIVE DESTINATION ${CMAKE_INSTALL_LIBDIR}
    LIBRARY DESTINATION ${CMAKE_INSTALL_LIBDIR}
    RUNTIME DESTINATION ${CMAKE_INSTALL_BINDIR}
)
install(DIRECTORY include/ DESTINATION ${CMAKE_INSTALL_INCLUDEDIR})
