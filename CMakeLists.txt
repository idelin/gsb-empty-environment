cmake_minimum_required(VERSION 3.16)
project(fb_verify VERSION 1.0.0 LANGUAGES CXX)

set(CMAKE_CXX_STANDARD 17)
set(CMAKE_CXX_STANDARD_REQUIRED ON)
set(CMAKE_CXX_EXTENSIONS OFF)

option(FB_VERIFY_BUILD_TESTS "Build the fb_verify test suite" ON)
option(FB_VERIFY_ENABLE_SANITIZERS "Enable Address/UB sanitizers on Clang/GCC" OFF)

add_library(fb_verify STATIC src/fb_verify.cpp)
add_library(fb_verify::fb_verify ALIAS fb_verify)
target_include_directories(fb_verify
    PUBLIC
        $<BUILD_INTERFACE:${CMAKE_CURRENT_SOURCE_DIR}/include>
        $<INSTALL_INTERFACE:include>
)
target_compile_features(fb_verify PUBLIC cxx_std_17)

if(MSVC)
    target_compile_options(fb_verify PRIVATE /W4 /permissive-)
else()
    target_compile_options(fb_verify PRIVATE -Wall -Wextra -Wpedantic)
endif()

if(FB_VERIFY_ENABLE_SANITIZERS)
    if(CMAKE_CXX_COMPILER_ID MATCHES "Clang|GNU")
        target_compile_options(fb_verify PUBLIC -fsanitize=address,undefined
                                               -fno-omit-frame-pointer)
        target_link_options(fb_verify PUBLIC -fsanitize=address,undefined)
    endif()
endif()

include(CTest)
if(BUILD_TESTING AND FB_VERIFY_BUILD_TESTS)
    add_executable(fb_verify_tests tests/fb_verify_tests.cpp)
    target_link_libraries(fb_verify_tests PRIVATE fb_verify::fb_verify)
    if(MSVC)
        target_compile_options(fb_verify_tests PRIVATE /W4 /permissive-)
    else()
        target_compile_options(fb_verify_tests PRIVATE -Wall -Wextra -Wpedantic)
    endif()
    add_test(NAME fb_verify_tests COMMAND fb_verify_tests)
endif()

include(GNUInstallDirs)
install(TARGETS fb_verify
    EXPORT fb_verifyTargets
    ARCHIVE DESTINATION ${CMAKE_INSTALL_LIBDIR}
    LIBRARY DESTINATION ${CMAKE_INSTALL_LIBDIR}
    RUNTIME DESTINATION ${CMAKE_INSTALL_BINDIR}
)
install(DIRECTORY include/ DESTINATION ${CMAKE_INSTALL_INCLUDEDIR})
install(EXPORT fb_verifyTargets
    FILE fb_verifyTargets.cmake
    NAMESPACE fb_verify::
    DESTINATION ${CMAKE_INSTALL_LIBDIR}/cmake/fb_verify
)
