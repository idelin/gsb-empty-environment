cmake_minimum_required(VERSION 3.16)

project(planar_arrangement
    VERSION 1.0.0
    DESCRIPTION "Robust planar arrangement and point location"
    LANGUAGES CXX)

# Some headless macOS SDK installations leave /usr/bin/ar behind an
# xcode-select shim even though the CommandLineTools copy is usable.
if(APPLE
   AND EXISTS "/Library/Developer/CommandLineTools/usr/bin/ar"
   AND CMAKE_AR STREQUAL "/usr/bin/ar")
    set(CMAKE_AR "/Library/Developer/CommandLineTools/usr/bin/ar" CACHE FILEPATH "" FORCE)
    set(CMAKE_RANLIB "/Library/Developer/CommandLineTools/usr/bin/ranlib" CACHE FILEPATH "" FORCE)
endif()

set(CMAKE_CXX_STANDARD 20)
set(CMAKE_CXX_STANDARD_REQUIRED ON)
set(CMAKE_CXX_EXTENSIONS OFF)

option(PLANAR_BUILD_TESTS "Build the library self-tests" ON)
option(PLANAR_BUILD_BENCH "Build the demonstration/benchmark executable" ON)

add_library(planar STATIC
    src/planar.cpp)
add_library(planar::planar ALIAS planar)
target_include_directories(planar
    PUBLIC
        $<BUILD_INTERFACE:${CMAKE_CURRENT_SOURCE_DIR}/include>
        $<INSTALL_INTERFACE:include>)
target_compile_features(planar PUBLIC cxx_std_20)

if(MSVC)
    target_compile_options(planar PRIVATE /W4 /permissive-)
else()
    target_compile_options(planar PRIVATE
        -Wall -Wextra -Wpedantic -Wconversion -Wshadow)
endif()

if(PLANAR_BUILD_TESTS)
    include(CTest)
    add_executable(planar_tests tests/planar_tests.cpp)
    target_link_libraries(planar_tests PRIVATE planar::planar)
    add_test(NAME planar_tests COMMAND planar_tests)
endif()

if(PLANAR_BUILD_BENCH)
    add_executable(planar_cli apps/planar_cli.cpp)
    target_link_libraries(planar_cli PRIVATE planar::planar)
endif()

include(GNUInstallDirs)
install(TARGETS planar
    EXPORT planarTargets
    ARCHIVE DESTINATION ${CMAKE_INSTALL_LIBDIR}
    INCLUDES DESTINATION ${CMAKE_INSTALL_INCLUDEDIR})
install(DIRECTORY include/ DESTINATION ${CMAKE_INSTALL_INCLUDEDIR})
install(EXPORT planarTargets
    FILE planarTargets.cmake
    NAMESPACE planar::
    DESTINATION ${CMAKE_INSTALL_LIBDIR}/cmake/planar)

include(CMakePackageConfigHelpers)
write_basic_package_version_file(
    "${CMAKE_CURRENT_BINARY_DIR}/planarConfigVersion.cmake"
    VERSION ${PROJECT_VERSION}
    COMPATIBILITY SameMajorVersion)
configure_package_config_file(
    "${CMAKE_CURRENT_SOURCE_DIR}/cmake/planarConfig.cmake.in"
    "${CMAKE_CURRENT_BINARY_DIR}/planarConfig.cmake"
    INSTALL_DESTINATION ${CMAKE_INSTALL_LIBDIR}/cmake/planar)
install(FILES
    "${CMAKE_CURRENT_BINARY_DIR}/planarConfig.cmake"
    "${CMAKE_CURRENT_BINARY_DIR}/planarConfigVersion.cmake"
    DESTINATION ${CMAKE_INSTALL_LIBDIR}/cmake/planar)
