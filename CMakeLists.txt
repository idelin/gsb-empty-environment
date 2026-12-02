cmake_minimum_required(VERSION 3.16)
project(w03_ab5f576888 CXX)
set(CMAKE_CXX_STANDARD 17)
set(CMAKE_CXX_STANDARD_REQUIRED ON)
set(CMAKE_CXX_EXTENSIONS OFF)

# Minimal macOS images sometimes expose /usr/bin/ar, /usr/bin/ranlib and
# /usr/bin/ld as xcode-select shims that fail when no active developer
# directory is configured, while the real Command Line Tools binaries exist
# under /Library/Developer/CommandLineTools/usr/bin. Prefer the real tools
# in that case; on normal Xcode/CLT setups the shims keep working and this
# block leaves CMake's selection untouched.
if(APPLE)
    set(_gsb_clt_bin "/Library/Developer/CommandLineTools/usr/bin")
    if(CMAKE_AR MATCHES "^/usr/bin/ar$" AND EXISTS "${_gsb_clt_bin}/ar")
        set(CMAKE_AR "${_gsb_clt_bin}/ar" CACHE FILEPATH "Static library archiver" FORCE)
    endif()
    if(CMAKE_RANLIB MATCHES "^/usr/bin/ranlib$" AND EXISTS "${_gsb_clt_bin}/ranlib")
        set(CMAKE_RANLIB "${_gsb_clt_bin}/ranlib" CACHE FILEPATH "Archive indexer" FORCE)
    endif()
    if(CMAKE_LINKER MATCHES "^/usr/bin/ld$" AND EXISTS "${_gsb_clt_bin}/ld")
        set(CMAKE_LINKER "${_gsb_clt_bin}/ld" CACHE FILEPATH "Linker" FORCE)
    endif()
endif()

if(NOT CMAKE_BUILD_TYPE AND NOT CMAKE_CONFIGURATION_TYPES)
    set(CMAKE_BUILD_TYPE Release CACHE STRING "Build type" FORCE)
endif()

add_library(gsb_chained_audit STATIC
    src/chained_fixups_audit.cpp
)
target_include_directories(gsb_chained_audit PUBLIC
    ${CMAKE_CURRENT_SOURCE_DIR}/include
)
target_compile_features(gsb_chained_audit PUBLIC cxx_std_17)
if(MSVC)
    target_compile_options(gsb_chained_audit PRIVATE /W4 /permissive-)
else()
    target_compile_options(gsb_chained_audit PRIVATE -Wall -Wextra -Wpedantic)
endif()

add_executable(macho_chain_audit src/cli/main.cpp)
target_link_libraries(macho_chain_audit PRIVATE gsb_chained_audit)
if(NOT MSVC)
    target_compile_options(macho_chain_audit PRIVATE -Wall -Wextra -Wpedantic)
endif()

enable_testing()

add_executable(test_chained_fixups
    tests/test_chained_fixups.cpp
)
target_link_libraries(test_chained_fixups PRIVATE gsb_chained_audit)
if(NOT MSVC)
    target_compile_options(test_chained_fixups PRIVATE -Wall -Wextra -Wpedantic)
endif()

add_test(
    NAME chained_fixups_unit_tests
    COMMAND test_chained_fixups
)

add_test(
    NAME cli_help
    COMMAND macho_chain_audit --help
)
