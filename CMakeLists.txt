cmake_minimum_required(VERSION 3.16)
project(dlms_hls_gmac LANGUAGES CXX VERSION 1.0.0)

# Some minimal macOS/sandbox images expose /usr/bin/ar and /usr/bin/ranlib as
# xcode-select shims that fail when no active developer directory is set.
# Prefer the real Command Line Tools binaries when present.
if(APPLE AND EXISTS "/Library/Developer/CommandLineTools/usr/bin/ar")
    set(CMAKE_AR "/Library/Developer/CommandLineTools/usr/bin/ar" CACHE FILEPATH "Static archiver" FORCE)
    if(EXISTS "/Library/Developer/CommandLineTools/usr/bin/ranlib")
        set(CMAKE_RANLIB "/Library/Developer/CommandLineTools/usr/bin/ranlib"
            CACHE FILEPATH "Static library indexer" FORCE)
    endif()
endif()

set(CMAKE_CXX_STANDARD 17)
set(CMAKE_CXX_STANDARD_REQUIRED ON)
set(CMAKE_CXX_EXTENSIONS OFF)

if(NOT CMAKE_BUILD_TYPE AND NOT CMAKE_CONFIGURATION_TYPES)
    set(CMAKE_BUILD_TYPE Release CACHE STRING "Build type" FORCE)
endif()

option(DLMS_BUILD_TESTS "Build the DLMS HLS-GMAC unit tests" ON)

add_library(dlms_hls STATIC
    src/common.cpp
    src/ber.cpp
    src/aarq.cpp
    src/security.cpp
    src/ic_tracker.cpp
    src/session.cpp
)

add_library(dlms::hls ALIAS dlms_hls)

target_include_directories(dlms_hls PUBLIC
    $<BUILD_INTERFACE:${CMAKE_CURRENT_SOURCE_DIR}/include>
)

if(MSVC)
    target_compile_options(dlms_hls PRIVATE /W4 /permissive-)
else()
    target_compile_options(dlms_hls PRIVATE -Wall -Wextra -Wpedantic -Wconversion -Wshadow)
endif()

set_target_properties(dlms_hls PROPERTIES
    POSITION_INDEPENDENT_CODE ON
    CXX_VISIBILITY_PRESET hidden
    VISIBILITY_INLINES_HIDDEN ON
)

include(GNUInstallDirs)
install(TARGETS dlms_hls
    ARCHIVE DESTINATION ${CMAKE_INSTALL_LIBDIR}
    LIBRARY DESTINATION ${CMAKE_INSTALL_LIBDIR}
    RUNTIME DESTINATION ${CMAKE_INSTALL_BINDIR})
install(DIRECTORY include/dlms DESTINATION ${CMAKE_INSTALL_INCLUDEDIR})

if(DLMS_BUILD_TESTS)
    enable_testing()

    add_executable(dlms_tests
        tests/test_dlms_hls.cpp
    )
    target_link_libraries(dlms_tests PRIVATE dlms_hls)
    target_include_directories(dlms_tests PRIVATE ${CMAKE_CURRENT_SOURCE_DIR}/tests)
    if(MSVC)
        target_compile_options(dlms_tests PRIVATE /W4)
    else()
        target_compile_options(dlms_tests PRIVATE -Wall -Wextra -Wpedantic)
    endif()

    add_test(NAME dlms_hls_unit_tests
             COMMAND dlms_tests)

    # Also expose a concise ctest label/timeout.
    set_tests_properties(dlms_hls_unit_tests PROPERTIES
        TIMEOUT 120
        LABELS "dlms;security;hls-gmac")
endif()
