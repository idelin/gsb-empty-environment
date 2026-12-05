cmake_minimum_required(VERSION 3.16)
project(xmpu_xppu_isolation LANGUAGES CXX)

set(CMAKE_CXX_STANDARD 17)
set(CMAKE_CXX_STANDARD_REQUIRED ON)
set(CMAKE_CXX_EXTENSIONS OFF)

add_library(xmpu_xppu_isolation STATIC src/isolation.cpp)
add_library(xmpu_xppu::isolation ALIAS xmpu_xppu_isolation)

target_include_directories(
    xmpu_xppu_isolation
    PUBLIC
        $<BUILD_INTERFACE:${CMAKE_CURRENT_SOURCE_DIR}/include>
        $<INSTALL_INTERFACE:include>)

if(MSVC)
    target_compile_options(xmpu_xppu_isolation PRIVATE /W4)
else()
    target_compile_options(xmpu_xppu_isolation PRIVATE -Wall -Wextra -Wpedantic)
endif()

include(CTest)
include(GNUInstallDirs)

if(BUILD_TESTING)
    add_executable(xmpu_xppu_tests tests/test_isolation.cpp)
    target_link_libraries(xmpu_xppu_tests PRIVATE xmpu_xppu_isolation)
    if(MSVC)
        target_compile_options(xmpu_xppu_tests PRIVATE /W4)
    else()
        target_compile_options(xmpu_xppu_tests PRIVATE -Wall -Wextra -Wpedantic)
    endif()
    add_test(NAME xmpu_xppu_tests COMMAND xmpu_xppu_tests)
endif()

install(
    TARGETS xmpu_xppu_isolation
    ARCHIVE DESTINATION ${CMAKE_INSTALL_LIBDIR}
    LIBRARY DESTINATION ${CMAKE_INSTALL_LIBDIR}
    RUNTIME DESTINATION ${CMAKE_INSTALL_BINDIR})
install(DIRECTORY include/ DESTINATION ${CMAKE_INSTALL_INCLUDEDIR})
