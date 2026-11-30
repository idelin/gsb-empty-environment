cmake_minimum_required(VERSION 3.16)

project(kmod_verifier LANGUAGES CXX)

set(CMAKE_CXX_STANDARD 17)
set(CMAKE_CXX_STANDARD_REQUIRED ON)
set(CMAKE_CXX_EXTENSIONS OFF)

function(kmod_verifier_strict_warnings target)
    if(CMAKE_CXX_COMPILER_ID MATCHES "Clang|GNU")
        target_compile_options(${target} PRIVATE
            -Wall
            -Wextra
            -Wconversion
            -Werror
        )
    endif()
endfunction()

add_library(kmod_verifier STATIC
    src/verifier.cpp
)
target_include_directories(kmod_verifier
    PUBLIC
        $<BUILD_INTERFACE:${CMAKE_CURRENT_SOURCE_DIR}/include>
        $<INSTALL_INTERFACE:include>
)
kmod_verifier_strict_warnings(kmod_verifier)

include(CTest)
if(BUILD_TESTING)
    add_executable(kmod_verifier_tests
        tests/test_verifier.cpp
    )
    target_link_libraries(kmod_verifier_tests PRIVATE kmod_verifier)
    kmod_verifier_strict_warnings(kmod_verifier_tests)
    add_test(NAME kmod_verifier_tests COMMAND kmod_verifier_tests)
endif()

include(GNUInstallDirs)
install(TARGETS kmod_verifier
    ARCHIVE DESTINATION ${CMAKE_INSTALL_LIBDIR}
)
install(DIRECTORY include/
    DESTINATION ${CMAKE_INSTALL_INCLUDEDIR}
)
