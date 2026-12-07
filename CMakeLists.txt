cmake_minimum_required(VERSION 3.16)
project(w08_330dcd083b LANGUAGES CXX)

set(CMAKE_CXX_STANDARD 17)
set(CMAKE_CXX_STANDARD_REQUIRED ON)
set(CMAKE_CXX_EXTENSIONS OFF)

if(NOT CMAKE_BUILD_TYPE AND NOT CMAKE_CONFIGURATION_TYPES)
    set(CMAKE_BUILD_TYPE Release CACHE STRING "Build type" FORCE)
endif()

if(CMAKE_CXX_COMPILER_ID MATCHES "Clang|GNU|AppleClang")
    add_compile_options(-Wall -Wextra -Wpedantic -Wshadow)
endif()

# Some host images expose the Apple xcode-select shims as /usr/bin/ar and
# /usr/bin/ranlib; those fail when no active developer directory is selected.
# Prefer the real archiver/ranlib shipped next to the detected compiler.
if(CMAKE_HOST_APPLE)
    get_filename_component(_arc_cxx_compiler_real "${CMAKE_CXX_COMPILER}" REALPATH)
    get_filename_component(_arc_tool_dir "${_arc_cxx_compiler_real}" DIRECTORY)
    if(EXISTS "${_arc_tool_dir}/ar")
        set(CMAKE_AR "${_arc_tool_dir}/ar" CACHE FILEPATH "Archiver" FORCE)
    endif()
    if(EXISTS "${_arc_tool_dir}/ranlib")
        set(CMAKE_RANLIB "${_arc_tool_dir}/ranlib" CACHE FILEPATH "Ranlib" FORCE)
    endif()
    unset(_arc_cxx_compiler_real)
    unset(_arc_tool_dir)
endif()

# ---------------------------------------------------------------------------
# Pure standard-library C++17 ARC v2 MPU / SecureShield verification library
# ---------------------------------------------------------------------------
add_library(arc_secure_shield STATIC
    src/secure_shield.cpp
)
target_include_directories(arc_secure_shield PUBLIC
    ${CMAKE_CURRENT_SOURCE_DIR}/include
)
set_target_properties(arc_secure_shield PROPERTIES
    POSITION_INDEPENDENT_CODE ON
    CXX_STANDARD 17
    CXX_STANDARD_REQUIRED ON
)
add_library(arc::secure_shield ALIAS arc_secure_shield)

# ---------------------------------------------------------------------------
# Unit tests (zero third-party dependencies; minimal built-in harness)
# ---------------------------------------------------------------------------
enable_testing()

add_executable(arc_mpu_tests
    tests/test_main.cpp
    tests/test_priority.cpp
    tests/test_alignment.cpp
    tests/test_cross_domain.cpp
    tests/test_background.cpp
    tests/test_secstat_audit.cpp
)
target_include_directories(arc_mpu_tests PRIVATE
    ${CMAKE_CURRENT_SOURCE_DIR}/tests
)
target_link_libraries(arc_mpu_tests PRIVATE arc_secure_shield)

add_test(NAME arc_mpu_unit_tests
    COMMAND arc_mpu_tests
)

# ---------------------------------------------------------------------------
# Host in-process integration example (also runs as a CTest smoke test)
# ---------------------------------------------------------------------------
add_executable(arc_mpu_example examples/host_integration.cpp)
target_link_libraries(arc_mpu_example PRIVATE arc_secure_shield)

add_test(NAME arc_mpu_host_integration_example
    COMMAND arc_mpu_example
)

# ---------------------------------------------------------------------------
# Optional installation for host integration
# ---------------------------------------------------------------------------
include(GNUInstallDirs)
install(TARGETS arc_secure_shield
    ARCHIVE DESTINATION ${CMAKE_INSTALL_LIBDIR}
    LIBRARY DESTINATION ${CMAKE_INSTALL_LIBDIR}
    RUNTIME DESTINATION ${CMAKE_INSTALL_BINDIR}
)
install(DIRECTORY include/arc
    DESTINATION ${CMAKE_INSTALL_INCLUDEDIR}
)
