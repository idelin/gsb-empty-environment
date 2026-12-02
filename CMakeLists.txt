cmake_minimum_required(VERSION 3.16)

if(APPLE)
    # Provisioned macOS environments may ship the Command Line Tools binaries
    # without a registered xcode-select shim; the /usr/bin/ar and /usr/bin/
    # ranlib stubs then fail with an xcode-select error.  Pin the real tools
    # when present.  Guarded so this is a no-op on Linux/Windows and on machines
    # where the CLT path does not exist (normal Xcode installs keep working).
    if(EXISTS "/Library/Developer/CommandLineTools/usr/bin/ar" AND
       EXISTS "/Library/Developer/CommandLineTools/usr/bin/ranlib")
        set(CMAKE_AR "/Library/Developer/CommandLineTools/usr/bin/ar"
            CACHE FILEPATH "Static archive archiver" FORCE)
        set(CMAKE_RANLIB "/Library/Developer/CommandLineTools/usr/bin/ranlib"
            CACHE FILEPATH "Archive indexer" FORCE)
    endif()
endif()

project(swf_abc_audit LANGUAGES CXX)

set(CMAKE_CXX_STANDARD 17)
set(CMAKE_CXX_STANDARD_REQUIRED ON)
set(CMAKE_CXX_EXTENSIONS OFF)

if(NOT CMAKE_BUILD_TYPE AND NOT CMAKE_CONFIGURATION_TYPES)
    set(CMAKE_BUILD_TYPE Release CACHE STRING "Build type" FORCE)
endif()

add_library(swf_abc_audit STATIC
    src/abc_audit.cpp
)
target_include_directories(swf_abc_audit PUBLIC
    ${CMAKE_CURRENT_SOURCE_DIR}/include
)
if(MSVC)
    target_compile_options(swf_abc_audit PRIVATE /W4 /permissive-)
else()
    target_compile_options(swf_abc_audit PRIVATE -Wall -Wextra -Wpedantic -Wno-unused-parameter)
endif()

add_executable(swf_abc_scan src/main.cpp)
target_link_libraries(swf_abc_scan PRIVATE swf_abc_audit)
if(MSVC)
    target_compile_options(swf_abc_scan PRIVATE /W4)
else()
    target_compile_options(swf_abc_scan PRIVATE -Wall -Wextra -Wpedantic)
endif()

include(GNUInstallDirs)
install(TARGETS swf_abc_audit
    ARCHIVE DESTINATION ${CMAKE_INSTALL_LIBDIR}
    LIBRARY DESTINATION ${CMAKE_INSTALL_LIBDIR}
    RUNTIME DESTINATION ${CMAKE_INSTALL_BINDIR})
install(TARGETS swf_abc_scan
    RUNTIME DESTINATION ${CMAKE_INSTALL_BINDIR})
install(DIRECTORY include/swf_abc
    DESTINATION ${CMAKE_INSTALL_INCLUDEDIR}
    FILES_MATCHING PATTERN "*.hpp")

option(SWF_ABC_BUILD_TESTS "Build the swf_abc_audit unit tests" ON)
if(SWF_ABC_BUILD_TESTS)
    enable_testing()
    add_executable(test_swf_abc tests/test_abc_audit.cpp)
    target_link_libraries(test_swf_abc PRIVATE swf_abc_audit)
    if(MSVC)
        target_compile_options(test_swf_abc PRIVATE /W4)
    else()
        target_compile_options(test_swf_abc PRIVATE -Wall -Wextra -Wpedantic)
    endif()
    add_test(NAME unit_tests COMMAND test_swf_abc)

    # End-to-end CLI checks against the binary fixtures under tests/fixtures
    # (regenerate with: node tools/gen_fixtures.js tests/fixtures).
    add_test(NAME cli_fixtures
        COMMAND sh ${CMAKE_CURRENT_SOURCE_DIR}/tests/run_cli_fixtures.sh
                $<TARGET_FILE:swf_abc_scan>
                ${CMAKE_CURRENT_SOURCE_DIR}/tests/fixtures)
endif()
