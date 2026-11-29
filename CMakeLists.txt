cmake_minimum_required(VERSION 3.16)

if(APPLE)
    set(_seccomp_clt_bin "/Library/Developer/CommandLineTools/usr/bin")
    if(NOT CMAKE_AR AND EXISTS "${_seccomp_clt_bin}/ar")
        set(CMAKE_AR "${_seccomp_clt_bin}/ar" CACHE FILEPATH
            "Archiver selected by seccomp_verifier")
    endif()
    if(NOT CMAKE_RANLIB AND EXISTS "${_seccomp_clt_bin}/ranlib")
        set(CMAKE_RANLIB "${_seccomp_clt_bin}/ranlib" CACHE FILEPATH
            "Ranlib selected by seccomp_verifier")
    endif()
endif()

project(w30_5be1caed9e CXX)
set(CMAKE_CXX_STANDARD 17)
set(CMAKE_CXX_STANDARD_REQUIRED ON)
set(CMAKE_CXX_EXTENSIONS OFF)

add_library(seccomp_verifier STATIC src/seccomp_verifier.cpp)
add_library(seccomp_verifier::seccomp_verifier ALIAS seccomp_verifier)
target_include_directories(
    seccomp_verifier
    PUBLIC
        $<BUILD_INTERFACE:${CMAKE_CURRENT_SOURCE_DIR}/include>
        $<INSTALL_INTERFACE:include>
)
target_compile_features(seccomp_verifier PUBLIC cxx_std_17)

if(MSVC)
    target_compile_options(seccomp_verifier PRIVATE /W4 /WX /permissive-)
else()
    target_compile_options(
        seccomp_verifier
        PRIVATE -Wall -Wextra -Wconversion -Werror
    )
endif()

include(CTest)
if(BUILD_TESTING)
    add_executable(
        seccomp_verifier_test
        tests/seccomp_verifier_test.cpp
    )
    target_link_libraries(
        seccomp_verifier_test
        PRIVATE seccomp_verifier::seccomp_verifier
    )
    if(MSVC)
        target_compile_options(
            seccomp_verifier_test
            PRIVATE /W4 /WX /permissive-
        )
    else()
        target_compile_options(
            seccomp_verifier_test
            PRIVATE -Wall -Wextra -Wconversion -Werror
        )
    endif()
    add_test(NAME seccomp_verifier_test COMMAND seccomp_verifier_test)
endif()

include(GNUInstallDirs)
install(
    TARGETS seccomp_verifier
    ARCHIVE DESTINATION ${CMAKE_INSTALL_LIBDIR}
    LIBRARY DESTINATION ${CMAKE_INSTALL_LIBDIR}
    RUNTIME DESTINATION ${CMAKE_INSTALL_BINDIR}
)
install(
    FILES include/seccomp_verifier.hpp
    DESTINATION ${CMAKE_INSTALL_INCLUDEDIR}
)
