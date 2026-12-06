cmake_minimum_required(VERSION 3.16)

project(scp03
    VERSION 1.0.0
    DESCRIPTION "Dependency-free GlobalPlatform SCP03 host-side module"
    LANGUAGES CXX)

set(CMAKE_CXX_STANDARD 17)
set(CMAKE_CXX_STANDARD_REQUIRED ON)
set(CMAKE_CXX_EXTENSIONS OFF)

# On command-line-tools-only macOS hosts /usr/bin/ar can be an xcrun shim.
if(APPLE AND EXISTS "/Library/Developer/CommandLineTools/usr/bin/ar")
    set(CMAKE_AR "/Library/Developer/CommandLineTools/usr/bin/ar")
    set(CMAKE_RANLIB "/Library/Developer/CommandLineTools/usr/bin/ranlib")
endif()

add_library(scp03
    src/aes128.cpp
    src/cmac.cpp
    src/kdf.cpp
    src/apdu.cpp
    src/secure_channel.cpp)

target_include_directories(scp03
    PUBLIC
        $<BUILD_INTERFACE:${CMAKE_CURRENT_SOURCE_DIR}/include>
        $<INSTALL_INTERFACE:include>)

target_compile_options(scp03 PRIVATE
    $<$<CXX_COMPILER_ID:AppleClang,Clang,GNU>:-Wall;-Wextra;-Wpedantic;-Wconversion;-Wshadow>)

include(CTest)
if(BUILD_TESTING)
    add_executable(scp03_tests tests/test_scp03.cpp)
    target_link_libraries(scp03_tests PRIVATE scp03)
    target_compile_options(scp03_tests PRIVATE
        $<$<CXX_COMPILER_ID:AppleClang,Clang,GNU>:-Wall;-Wextra;-Wpedantic;-Wconversion;-Wshadow>)
    add_test(NAME scp03_tests COMMAND scp03_tests)
endif()

include(GNUInstallDirs)
include(CMakePackageConfigHelpers)

install(TARGETS scp03
    EXPORT scp03Targets
    ARCHIVE DESTINATION ${CMAKE_INSTALL_LIBDIR}
    LIBRARY DESTINATION ${CMAKE_INSTALL_LIBDIR}
    RUNTIME DESTINATION ${CMAKE_INSTALL_BINDIR})
install(DIRECTORY include/ DESTINATION ${CMAKE_INSTALL_INCLUDEDIR})
install(EXPORT scp03Targets
    FILE scp03Targets.cmake
    NAMESPACE scp03::
    DESTINATION ${CMAKE_INSTALL_LIBDIR}/cmake/scp03)

configure_package_config_file(
    cmake/scp03Config.cmake.in
    ${CMAKE_CURRENT_BINARY_DIR}/scp03Config.cmake
    INSTALL_DESTINATION ${CMAKE_INSTALL_LIBDIR}/cmake/scp03)
write_basic_package_version_file(
    ${CMAKE_CURRENT_BINARY_DIR}/scp03ConfigVersion.cmake
    VERSION ${PROJECT_VERSION}
    COMPATIBILITY SameMajorVersion)
install(FILES
    ${CMAKE_CURRENT_BINARY_DIR}/scp03Config.cmake
    ${CMAKE_CURRENT_BINARY_DIR}/scp03ConfigVersion.cmake
    DESTINATION ${CMAKE_INSTALL_LIBDIR}/cmake/scp03)
