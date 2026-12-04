cmake_minimum_required(VERSION 3.16)
project(gsb_mesh_verifier VERSION 1.0.0 LANGUAGES CXX)

set(CMAKE_CXX_STANDARD 17)
set(CMAKE_CXX_STANDARD_REQUIRED ON)
set(CMAKE_CXX_EXTENSIONS OFF)

if(NOT CMAKE_BUILD_TYPE AND NOT CMAKE_CONFIGURATION_TYPES)
    set(CMAKE_BUILD_TYPE Release CACHE STRING "Build type" FORCE)
endif()

option(GSB_MESH_BUILD_TESTS "Build GSB Mesh unit tests" ON)

# Some minimal command-line environments expose /usr/bin/ar as an Xcode
# selection shim while the real toolchain lives next to the resolved compiler.
# Prefer that companion archiver so a plain CMake configure/build works.
if(APPLE)
    get_filename_component(gsb_cxx_compiler_real "${CMAKE_CXX_COMPILER}" REALPATH)
    get_filename_component(gsb_toolchain_bin "${gsb_cxx_compiler_real}" DIRECTORY)
    if(EXISTS "${gsb_toolchain_bin}/ar")
        set(CMAKE_AR "${gsb_toolchain_bin}/ar" CACHE FILEPATH "Archiver" FORCE)
        if(EXISTS "${gsb_toolchain_bin}/ranlib")
            set(CMAKE_RANLIB "${gsb_toolchain_bin}/ranlib" CACHE FILEPATH "Ranlib" FORCE)
        endif()
    endif()
endif()

add_library(gsb_mesh_core STATIC
    src/mesh_types.cpp
    src/aes_cmac.cpp
    src/kdf.cpp
    src/ccm.cpp
    src/network.cpp
    src/transport.cpp
    src/replay.cpp
    src/monitor.cpp
)

target_include_directories(gsb_mesh_core PUBLIC
    $<BUILD_INTERFACE:${CMAKE_CURRENT_SOURCE_DIR}/include>
)

if(MSVC)
    target_compile_options(gsb_mesh_core PRIVATE /W4 /permissive-)
else()
    target_compile_options(gsb_mesh_core PRIVATE -Wall -Wextra -Wpedantic -Wshadow)
endif()

if(GSB_MESH_BUILD_TESTS)
    enable_testing()
    add_executable(gsb_mesh_tests
        tests/test_aes.hpp
        tests/test_framework.hpp
        tests/test_helpers.hpp
        tests/mesh_scenario.hpp
        tests/test_crypto.cpp
        tests/test_network_transport.cpp
        tests/test_monitor_scenarios.cpp
        tests/test_main.cpp
    )
    target_include_directories(gsb_mesh_tests PRIVATE
        ${CMAKE_CURRENT_SOURCE_DIR}/tests
    )
    target_link_libraries(gsb_mesh_tests PRIVATE gsb_mesh_core)

    if(MSVC)
        target_compile_options(gsb_mesh_tests PRIVATE /W4 /permissive-)
    else()
        target_compile_options(gsb_mesh_tests PRIVATE -Wall -Wextra -Wpedantic -Wshadow)
    endif()

    add_test(NAME gsb_mesh_unit_tests COMMAND gsb_mesh_tests)
endif()

include(GNUInstallDirs)
install(TARGETS gsb_mesh_core
    ARCHIVE DESTINATION ${CMAKE_INSTALL_LIBDIR}
    LIBRARY DESTINATION ${CMAKE_INSTALL_LIBDIR}
    RUNTIME DESTINATION ${CMAKE_INSTALL_BINDIR}
)
install(DIRECTORY include/
    DESTINATION ${CMAKE_INSTALL_INCLUDEDIR}
    FILES_MATCHING PATTERN "*.hpp"
)
