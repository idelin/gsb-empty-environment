cmake_minimum_required(VERSION 3.16)
project(squashfs_inspector LANGUAGES CXX)

set(CMAKE_CXX_STANDARD 17)
set(CMAKE_CXX_STANDARD_REQUIRED ON)
set(CMAKE_CXX_EXTENSIONS OFF)

add_library(squashfs_inspector
    src/squashfs_inspector.cpp
)
add_library(squashfs::inspector ALIAS squashfs_inspector)

target_include_directories(squashfs_inspector
    PUBLIC
        $<BUILD_INTERFACE:${CMAKE_CURRENT_SOURCE_DIR}/include>
        $<INSTALL_INTERFACE:include>
)

if(MSVC)
    target_compile_options(squashfs_inspector PRIVATE /W4)
else()
    target_compile_options(squashfs_inspector PRIVATE -Wall -Wextra -Wpedantic)
endif()

include(CTest)
if(BUILD_TESTING)
    add_executable(squashfs_inspector_tests
        tests/test_squashfs_inspector.cpp
    )
    target_link_libraries(squashfs_inspector_tests PRIVATE squashfs_inspector)
    add_test(NAME squashfs_inspector_tests COMMAND squashfs_inspector_tests)
endif()

include(GNUInstallDirs)
install(TARGETS squashfs_inspector
    ARCHIVE DESTINATION ${CMAKE_INSTALL_LIBDIR}
    LIBRARY DESTINATION ${CMAKE_INSTALL_LIBDIR}
    RUNTIME DESTINATION ${CMAKE_INSTALL_BINDIR}
)
install(FILES include/squashfs_inspector.hpp
    DESTINATION ${CMAKE_INSTALL_INCLUDEDIR}
)
