cmake_minimum_required(VERSION 3.16)

# On macOS the /usr/bin/ar and /usr/bin/ranlib entries are xcode-select
# dispatch stubs. In sandboxes without an active developer directory they fail
# while the real archivers shipped with the Command Line Tools / Xcode work.
# Prefer those real binaries before language detection seeds CMAKE_AR.
if(CMAKE_HOST_APPLE)
    if(NOT CMAKE_AR OR CMAKE_AR STREQUAL "/usr/bin/ar")
        find_program(ROTV_REAL_AR
            NAMES ar
            HINTS
                /Library/Developer/CommandLineTools/usr/bin
                /Applications/Xcode.app/Contents/Developer/Toolchains/XcodeDefault.xctoolchain/usr/bin
            NO_DEFAULT_PATH)
        if(ROTV_REAL_AR)
            set(CMAKE_AR "${ROTV_REAL_AR}" CACHE FILEPATH "Archiver used by rot_verify" FORCE)
            get_filename_component(_rotv_tool_bin "${ROTV_REAL_AR}" DIRECTORY)
            if(EXISTS "${_rotv_tool_bin}/ranlib")
                set(CMAKE_RANLIB "${_rotv_tool_bin}/ranlib" CACHE FILEPATH "Ranlib used by rot_verify" FORCE)
            endif()
        endif()
    endif()
endif()

project(w04_b2a233cb78 CXX)

set(CMAKE_CXX_STANDARD 17)
set(CMAKE_CXX_STANDARD_REQUIRED ON)
set(CMAKE_CXX_EXTENSIONS OFF)

if(NOT CMAKE_BUILD_TYPE AND NOT CMAKE_CONFIGURATION_TYPES)
    set(CMAKE_BUILD_TYPE Release CACHE STRING "Build type" FORCE)
endif()

option(ROTV_BUILD_TESTS "Build rot_verify unit tests" ON)
option(ROTV_BUILD_EXAMPLES "Build rot_verify examples" ON)
option(ROTV_WERROR "Treat compiler warnings as errors" ON)

add_library(rot_verify STATIC
    src/sha384.cpp
    src/error.cpp
    src/manifest.cpp
    src/policy.cpp
    src/dice.cpp)

add_library(rot_verify::rot_verify ALIAS rot_verify)

target_include_directories(rot_verify PUBLIC
    $<BUILD_INTERFACE:${CMAKE_CURRENT_SOURCE_DIR}/include>
    $<INSTALL_INTERFACE:include>)

target_compile_features(rot_verify PUBLIC cxx_std_17)

set(ROTV_WARNING_FLAGS
    -Wall -Wextra -Wpedantic
    -Wshadow -Wconversion -Wsign-conversion
    -Wold-style-cast -Wnon-virtual-dtor)

if(ROTV_WERROR)
    list(APPEND ROTV_WARNING_FLAGS -Werror)
endif()

target_compile_options(rot_verify PRIVATE ${ROTV_WARNING_FLAGS})

if(ROTV_BUILD_TESTS)
    enable_testing()

    add_executable(rotv_tests
        tests/main.cpp
        tests/test_sha384.cpp
        tests/test_manifest.cpp
        tests/test_chain.cpp
        tests/manifest_fixture.cpp)

    target_include_directories(rotv_tests PRIVATE tests)
    target_link_libraries(rotv_tests PRIVATE rot_verify)
    target_compile_options(rotv_tests PRIVATE ${ROTV_WARNING_FLAGS})

    add_test(NAME rotv_unit_tests COMMAND rotv_tests)
endif()

if(ROTV_BUILD_EXAMPLES)
    add_executable(rotv_quickstart examples/quickstart.cpp)
    target_link_libraries(rotv_quickstart PRIVATE rot_verify)
    target_compile_options(rotv_quickstart PRIVATE ${ROTV_WARNING_FLAGS})
endif()

install(TARGETS rot_verify
    ARCHIVE DESTINATION lib
    LIBRARY DESTINATION lib
    RUNTIME DESTINATION bin)

install(DIRECTORY include/rot_verify DESTINATION include)
