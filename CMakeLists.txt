cmake_minimum_required(VERSION 3.16)
project(w03_69523968c3 CXX)
set(CMAKE_CXX_STANDARD 17)
set(CMAKE_CXX_STANDARD_REQUIRED ON)
set(CMAKE_CXX_EXTENSIONS OFF)

# Some macOS sandboxes expose /usr/bin/ar as an xcode-select shim while the
# real archiver lives next to the resolved clang binary. Prefer that toolchain
# directory when available; normal systems keep CMake's default discovery.
if(APPLE)
    get_filename_component(ft_wlc_compiler_real "${CMAKE_CXX_COMPILER}" REALPATH)
    get_filename_component(ft_wlc_tool_dir "${ft_wlc_compiler_real}" DIRECTORY)
    if(EXISTS "${ft_wlc_tool_dir}/ar")
        set(CMAKE_AR "${ft_wlc_tool_dir}/ar" CACHE FILEPATH "Static archiver" FORCE)
        if(EXISTS "${ft_wlc_tool_dir}/ranlib")
            set(CMAKE_RANLIB "${ft_wlc_tool_dir}/ranlib" CACHE FILEPATH "Archive indexer" FORCE)
        endif()
    endif()
endif()

if(NOT CMAKE_BUILD_TYPE AND NOT CMAKE_CONFIGURATION_TYPES)
    set(CMAKE_BUILD_TYPE Release CACHE STRING "Build type" FORCE)
endif()

option(FT_WLC_BUILD_TESTS "Build the FT WLC C++17 unit tests" ON)

add_library(ft_wlc STATIC
    src/bytes.cpp
    src/status.cpp
    src/crypto.cpp
    src/ie.cpp
    src/keys.cpp
    src/mic.cpp
    src/session.cpp
    src/frame.cpp
    src/verifier.cpp
)

add_library(ft_wlc::ft_wlc ALIAS ft_wlc)

target_include_directories(ft_wlc PUBLIC
    $<BUILD_INTERFACE:${CMAKE_CURRENT_SOURCE_DIR}/include>
)

target_compile_options(ft_wlc PRIVATE
    -Wall
    -Wextra
    -Wpedantic
)

if(FT_WLC_BUILD_TESTS)
    enable_testing()

    add_executable(ft_wlc_tests
        tests/test_ft_wlc.cpp
    )

    target_link_libraries(ft_wlc_tests PRIVATE ft_wlc::ft_wlc)

    target_compile_options(ft_wlc_tests PRIVATE
        -Wall
        -Wextra
        -Wpedantic
    )

    add_test(
        NAME ft_wlc_unit_tests
        COMMAND ft_wlc_tests
    )
endif()
