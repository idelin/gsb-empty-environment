cmake_minimum_required(VERSION 3.16)
project(w06_b18576658e CXX)
set(CMAKE_CXX_STANDARD 17)
set(CMAKE_CXX_STANDARD_REQUIRED ON)
set(CMAKE_CXX_EXTENSIONS OFF)

# Some macOS sandboxes ship /usr/bin/ar as an xcode-select shim that fails when
# no active developer directory is configured, while the real archiver lives
# next to the Clang binary. Prefer that sibling tool when present.
if(APPLE)
    get_filename_component(_iso9660_cxx_real "${CMAKE_CXX_COMPILER}" REALPATH)
    get_filename_component(_iso9660_toolchain_bin "${_iso9660_cxx_real}" DIRECTORY)
    if(EXISTS "${_iso9660_toolchain_bin}/ar")
        set(CMAKE_AR "${_iso9660_toolchain_bin}/ar" CACHE FILEPATH "Archiver" FORCE)
        if(EXISTS "${_iso9660_toolchain_bin}/ranlib")
            set(CMAKE_RANLIB "${_iso9660_toolchain_bin}/ranlib" CACHE FILEPATH "Ranlib" FORCE)
        endif()
    endif()
endif()

option(ISO9660SCAN_BUILD_TESTS "Build iso9660_scan unit tests" ON)
option(ISO9660SCAN_BUILD_TOOLS "Build iso9660-scan CLI and sample generator" ON)

add_library(iso9660_scan STATIC
    src/iso9660_scan.cpp
    src/engine.cpp
    src/report.cpp
)

target_include_directories(iso9660_scan PUBLIC
    $<BUILD_INTERFACE:${CMAKE_CURRENT_SOURCE_DIR}/include>
)

if(CMAKE_CXX_COMPILER_ID MATCHES "Clang|GNU")
    target_compile_options(iso9660_scan PRIVATE -Wall -Wextra -Wpedantic)
endif()

add_library(iso9660scan::iso9660_scan ALIAS iso9660_scan)

if(ISO9660SCAN_BUILD_TOOLS)
    add_executable(iso9660_scan_cli tools/iso9660_scan_cli.cpp)
    target_link_libraries(iso9660_scan_cli PRIVATE iso9660_scan)
    if(CMAKE_CXX_COMPILER_ID MATCHES "Clang|GNU")
        target_compile_options(iso9660_scan_cli PRIVATE -Wall -Wextra -Wpedantic)
    endif()

    add_executable(gen_samples tools/gen_samples.cpp)
    target_include_directories(gen_samples PRIVATE
        ${CMAKE_CURRENT_SOURCE_DIR}/tests
    )
    if(CMAKE_CXX_COMPILER_ID MATCHES "Clang|GNU")
        target_compile_options(gen_samples PRIVATE -Wall -Wextra -Wpedantic)
    endif()

    add_executable(iso9660_quick_scan examples/quick_scan.cpp)
    target_link_libraries(iso9660_quick_scan PRIVATE iso9660_scan)
    if(CMAKE_CXX_COMPILER_ID MATCHES "Clang|GNU")
        target_compile_options(iso9660_quick_scan PRIVATE -Wall -Wextra -Wpedantic)
    endif()
endif()

if(ISO9660SCAN_BUILD_TESTS)
    enable_testing()
    add_subdirectory(tests)
endif()

include(GNUInstallDirs)
install(TARGETS iso9660_scan
    ARCHIVE DESTINATION ${CMAKE_INSTALL_LIBDIR}
    LIBRARY DESTINATION ${CMAKE_INSTALL_LIBDIR}
    RUNTIME DESTINATION ${CMAKE_INSTALL_BINDIR}
)
install(DIRECTORY include/iso9660scan
    DESTINATION ${CMAKE_INSTALL_INCLUDEDIR}
)
