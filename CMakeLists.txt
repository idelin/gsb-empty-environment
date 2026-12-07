cmake_minimum_required(VERSION 3.16)

# In some sandboxed macOS images the /usr/bin/ar and /usr/bin/ranlib shims
# delegate to xcode-select, which has no active developer directory. Prefer
# the real Command Line Tools archiver when it is present.
if(APPLE)
    set(_omf_clt_bin "/Library/Developer/CommandLineTools/usr/bin")
    if(EXISTS "${_omf_clt_bin}/ar")
        set(CMAKE_AR "${_omf_clt_bin}/ar" CACHE FILEPATH "Archiver" FORCE)
    endif()
    if(EXISTS "${_omf_clt_bin}/ranlib")
        set(CMAKE_RANLIB "${_omf_clt_bin}/ranlib" CACHE FILEPATH "Ranlib" FORCE)
    endif()
endif()

project(w08_32c1772344 CXX)
set(CMAKE_CXX_STANDARD 17)
set(CMAKE_CXX_STANDARD_REQUIRED ON)
set(CMAKE_CXX_EXTENSIONS OFF)

if(NOT CMAKE_BUILD_TYPE AND NOT CMAKE_CONFIGURATION_TYPES)
    set(CMAKE_BUILD_TYPE Release CACHE STRING "Build type" FORCE)
endif()

if(CMAKE_CXX_COMPILER_ID MATCHES "GNU|Clang|AppleClang")
    add_compile_options(-Wall -Wextra -Wpedantic -Wshadow)
endif()

# Core static library: pure C++17 standard library only.
add_library(omf386 STATIC
    src/omf.cpp
    src/omf_json.cpp
)
target_include_directories(omf386 PUBLIC
    $<BUILD_INTERFACE:${CMAKE_CURRENT_SOURCE_DIR}/include>
)
set_target_properties(omf386 PROPERTIES
    POSITION_INDEPENDENT_CODE ON
    CXX_STANDARD 17
    CXX_STANDARD_REQUIRED ON
)

# Command-line scanner.
add_executable(omfscan tools/omfscan.cpp)
target_link_libraries(omfscan PRIVATE omf386)
set_target_properties(omfscan PROPERTIES CXX_STANDARD 17 CXX_STANDARD_REQUIRED ON)

# Fixture generator (development tool; reuses the test builder header).
add_executable(omfgen tools/gen_samples.cpp)
target_include_directories(omfgen PRIVATE ${CMAKE_CURRENT_SOURCE_DIR}/tests)
set_target_properties(omfgen PROPERTIES CXX_STANDARD 17 CXX_STANDARD_REQUIRED ON)

# Unit test suite (self-contained minimal framework, no external deps).
enable_testing()
add_executable(omf386_tests tests/test_omf.cpp)
target_include_directories(omf386_tests PRIVATE ${CMAKE_CURRENT_SOURCE_DIR}/tests)
target_link_libraries(omf386_tests PRIVATE omf386)
set_target_properties(omf386_tests PROPERTIES CXX_STANDARD 17 CXX_STANDARD_REQUIRED ON)

add_test(NAME omf386_unit_tests COMMAND omf386_tests)

# Smoke test: the CLI must emit parseable JSON for a clean canonical module is
# exercised through the unit suite; additionally run the CLI help path.
add_test(NAME omfscan_help COMMAND omfscan --help)

# End-to-end fixture checks using the checked-in samples. The malicious samples
# must make omfscan exit non-zero (findings -> exit 1); WILL_FAIL asserts that.
add_test(NAME sample_valid_clean
         COMMAND omfscan ${CMAKE_CURRENT_SOURCE_DIR}/samples/valid_module.omf)
set_tests_properties(sample_valid_clean PROPERTIES PASS_REGULAR_EXPRESSION "status.*clean")

foreach(fixture mal_checksum mal_lidata_bomb mal_segment_oob mal_thread
                mal_patch_overlap mal_orphan)
    add_test(NAME sample_${fixture}
             COMMAND omfscan ${CMAKE_CURRENT_SOURCE_DIR}/samples/${fixture}.omf)
    set_tests_properties(sample_${fixture} PROPERTIES WILL_FAIL TRUE)
endforeach()

# Optional installation for embedding the library in the review host.
include(GNUInstallDirs)
install(TARGETS omf386
        ARCHIVE DESTINATION ${CMAKE_INSTALL_LIBDIR}
        LIBRARY DESTINATION ${CMAKE_INSTALL_LIBDIR})
install(DIRECTORY include/omf386 DESTINATION ${CMAKE_INSTALL_INCLUDEDIR})
install(TARGETS omfscan RUNTIME DESTINATION ${CMAKE_INSTALL_BINDIR})
