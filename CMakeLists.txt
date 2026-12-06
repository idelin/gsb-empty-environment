cmake_minimum_required(VERSION 3.16)

project(dxbc_safety VERSION 1.0.0 LANGUAGES CXX)

include(GNUInstallDirs)
include(CMakePackageConfigHelpers)

# Some headless macOS environments leave /usr/bin/ar as an xcode-select shim
# even though the CommandLineTools archiver is available. Prefer the real tool
# so an otherwise self-contained build does not fail while creating the archive.
if(APPLE AND CMAKE_AR STREQUAL "/usr/bin/ar" AND
   EXISTS "/Library/Developer/CommandLineTools/usr/bin/ar")
    set(CMAKE_AR "/Library/Developer/CommandLineTools/usr/bin/ar" CACHE FILEPATH "" FORCE)
    if(EXISTS "/Library/Developer/CommandLineTools/usr/bin/ranlib")
        set(CMAKE_RANLIB "/Library/Developer/CommandLineTools/usr/bin/ranlib"
            CACHE FILEPATH "" FORCE)
    endif()
endif()

add_library(dxbc_safety src/dxbc_safety.cpp)
add_library(dxbc::safety ALIAS dxbc_safety)
set_target_properties(dxbc_safety PROPERTIES EXPORT_NAME safety)

target_include_directories(dxbc_safety
    PUBLIC
        $<BUILD_INTERFACE:${CMAKE_CURRENT_SOURCE_DIR}/include>
        $<INSTALL_INTERFACE:${CMAKE_INSTALL_INCLUDEDIR}>
)
target_compile_features(dxbc_safety PUBLIC cxx_std_17)

if(MSVC)
    target_compile_options(dxbc_safety PRIVATE /W4 /permissive-)
else()
    target_compile_options(dxbc_safety PRIVATE -Wall -Wextra -Wpedantic)
endif()

add_executable(dxbc_check tools/dxbc_check.cpp)
target_link_libraries(dxbc_check PRIVATE dxbc_safety)

option(DXBC_BUILD_TESTS "Build DXBC safety acceptance tests" ON)
if(DXBC_BUILD_TESTS)
    enable_testing()
    add_executable(dxbc_acceptance_tests tests/acceptance_tests.cpp)
    target_link_libraries(dxbc_acceptance_tests PRIVATE dxbc_safety)
    add_test(NAME dxbc_acceptance_tests COMMAND dxbc_acceptance_tests)
endif()

install(TARGETS dxbc_safety dxbc_check
    EXPORT dxbcSafetyTargets
    ARCHIVE DESTINATION ${CMAKE_INSTALL_LIBDIR}
    RUNTIME DESTINATION ${CMAKE_INSTALL_BINDIR}
)
install(DIRECTORY include/ DESTINATION ${CMAKE_INSTALL_INCLUDEDIR})
install(EXPORT dxbcSafetyTargets
    FILE dxbcSafetyTargets.cmake
    NAMESPACE dxbc::
    DESTINATION ${CMAKE_INSTALL_LIBDIR}/cmake/dxbc_safety
)

configure_package_config_file(
    cmake/dxbcSafetyConfig.cmake.in
    ${CMAKE_CURRENT_BINARY_DIR}/dxbc_safetyConfig.cmake
    INSTALL_DESTINATION ${CMAKE_INSTALL_LIBDIR}/cmake/dxbc_safety
)
write_basic_package_version_file(
    ${CMAKE_CURRENT_BINARY_DIR}/dxbc_safetyConfigVersion.cmake
    VERSION ${PROJECT_VERSION}
    COMPATIBILITY SameMajorVersion
)
install(FILES
    ${CMAKE_CURRENT_BINARY_DIR}/dxbc_safetyConfig.cmake
    ${CMAKE_CURRENT_BINARY_DIR}/dxbc_safetyConfigVersion.cmake
    DESTINATION ${CMAKE_INSTALL_LIBDIR}/cmake/dxbc_safety
)
