cmake_minimum_required(VERSION 3.16)

# Apple's /usr/bin/ar shim requires a working xcode-select configuration.  In
# restricted build hosts the standalone Command Line Tools are present but not
# selected, so prefer their archiver when available.
if(APPLE AND EXISTS "/Library/Developer/CommandLineTools/usr/bin/ar")
    set(CMAKE_AR "/Library/Developer/CommandLineTools/usr/bin/ar"
        CACHE FILEPATH "Archiver" FORCE)
    set(CMAKE_RANLIB "/Library/Developer/CommandLineTools/usr/bin/ranlib"
        CACHE FILEPATH "Ranlib" FORCE)
endif()

project(ods_static_scan LANGUAGES CXX)

set(CMAKE_CXX_STANDARD 17)
set(CMAKE_CXX_STANDARD_REQUIRED ON)
set(CMAKE_CXX_EXTENSIONS OFF)

add_library(ods_scan STATIC src/ods_scan.cpp)
target_include_directories(ods_scan PUBLIC ${CMAKE_CURRENT_SOURCE_DIR}/include)
target_compile_features(ods_scan PUBLIC cxx_std_17)

if(MSVC)
    target_compile_options(ods_scan PRIVATE /W4 /permissive-)
else()
    target_compile_options(ods_scan PRIVATE -Wall -Wextra -Wpedantic)
endif()

add_executable(ods_scan_cli tools/ods_scan_cli.cpp)
target_link_libraries(ods_scan_cli PRIVATE ods_scan)

enable_testing()
add_executable(ods_scan_tests tests/ods_scan_tests.cpp)
target_link_libraries(ods_scan_tests PRIVATE ods_scan)
add_test(NAME ods_scan_tests COMMAND ods_scan_tests)
