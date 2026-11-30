cmake_minimum_required(VERSION 3.16)
project(uefi_authenticated_variable LANGUAGES CXX)

set(CMAKE_CXX_STANDARD 17)
set(CMAKE_CXX_STANDARD_REQUIRED ON)
set(CMAKE_CXX_EXTENSIONS OFF)

add_library(uefi_auth src/auth.cpp)
add_library(uefi::auth ALIAS uefi_auth)
target_include_directories(uefi_auth
    PUBLIC
        $<BUILD_INTERFACE:${CMAKE_CURRENT_SOURCE_DIR}/include>
        $<INSTALL_INTERFACE:include>
)
target_compile_features(uefi_auth PUBLIC cxx_std_17)

if(MSVC)
    target_compile_options(uefi_auth PRIVATE /W4 /WX /permissive-)
else()
    target_compile_options(uefi_auth PRIVATE
        -Wall -Wextra -Wconversion -Werror
    )
endif()

option(UEFI_AUTH_BUILD_TESTS "Build the zero-dependency test executable" ON)
if(UEFI_AUTH_BUILD_TESTS)
    enable_testing()
    add_executable(uefi_auth_tests tests/auth_tests.cpp)
    target_link_libraries(uefi_auth_tests PRIVATE uefi_auth)
    if(MSVC)
        target_compile_options(uefi_auth_tests PRIVATE /W4 /WX /permissive-)
    else()
        target_compile_options(uefi_auth_tests PRIVATE
            -Wall -Wextra -Wconversion -Werror
        )
    endif()
    add_test(NAME uefi_auth_tests COMMAND uefi_auth_tests)
endif()

include(GNUInstallDirs)
install(TARGETS uefi_auth
    EXPORT uefi_authTargets
    ARCHIVE DESTINATION ${CMAKE_INSTALL_LIBDIR}
    LIBRARY DESTINATION ${CMAKE_INSTALL_LIBDIR}
    RUNTIME DESTINATION ${CMAKE_INSTALL_BINDIR}
)
install(DIRECTORY include/ DESTINATION ${CMAKE_INSTALL_INCLUDEDIR})
