cmake_minimum_required(VERSION 3.16)
project(w04_d29eac82f8 CXX)

# Minimal macOS sandboxes may expose /usr/bin/ar and /usr/bin/ranlib as
# xcode-select shims that fail when no Xcode developer directory is active.
# Prefer the real Command Line Tools binaries when they are installed; on
# other platforms this path does not exist and the block is a no-op.
if(APPLE AND EXISTS "/Library/Developer/CommandLineTools/usr/bin/ar")
    set(ENV{PATH} "/Library/Developer/CommandLineTools/usr/bin:$ENV{PATH}")
    set(CMAKE_AR "/Library/Developer/CommandLineTools/usr/bin/ar"
        CACHE FILEPATH "Archiver for static libraries" FORCE)
    if(EXISTS "/Library/Developer/CommandLineTools/usr/bin/ranlib")
        set(CMAKE_RANLIB "/Library/Developer/CommandLineTools/usr/bin/ranlib"
            CACHE FILEPATH "Ranlib for static libraries" FORCE)
    endif()
endif()

set(CMAKE_CXX_STANDARD 17)
set(CMAKE_CXX_STANDARD_REQUIRED ON)
set(CMAKE_CXX_EXTENSIONS OFF)

if(NOT CMAKE_BUILD_TYPE AND NOT CMAKE_CONFIGURATION_TYPES)
    set(CMAKE_BUILD_TYPE Release CACHE STRING "Build type" FORCE)
endif()

option(TCG_OPAL_BUILD_TESTS "Build the TCG Opal library test suite" ON)
option(TCG_OPAL_BUILD_EXAMPLES "Build the TCG Opal control-plane demo" ON)

add_library(tcg_opal STATIC
    src/types.cpp
    src/sha256.cpp
    src/token.cpp
    src/packet.cpp
    src/ranges.cpp
    src/session.cpp
    src/mbr_shadow.cpp
    src/command.cpp
    src/control_plane.cpp
)

add_library(opal::tcg_opal ALIAS tcg_opal)

target_include_directories(tcg_opal PUBLIC
    $<BUILD_INTERFACE:${CMAKE_CURRENT_SOURCE_DIR}/include>
    $<INSTALL_INTERFACE:include>
)

if(CMAKE_CXX_COMPILER_ID MATCHES "Clang|GNU")
    target_compile_options(tcg_opal PRIVATE
        -Wall -Wextra -Wpedantic -Wshadow -Wconversion
    )
endif()

# The control-plane facade uses std::mutex; the protocol core itself is
# allocation-only standard C++ and needs no threading support.
set(THREADS_PREFER_PTHREAD_FLAG ON)
find_package(Threads REQUIRED)
target_link_libraries(tcg_opal PUBLIC Threads::Threads)

include(GNUInstallDirs)
install(TARGETS tcg_opal
    ARCHIVE DESTINATION ${CMAKE_INSTALL_LIBDIR}
    LIBRARY DESTINATION ${CMAKE_INSTALL_LIBDIR}
    RUNTIME DESTINATION ${CMAKE_INSTALL_BINDIR}
)
install(DIRECTORY include/tcg_opal DESTINATION ${CMAKE_INSTALL_INCLUDEDIR})

if(TCG_OPAL_BUILD_TESTS)
    enable_testing()
    add_executable(opal_tests
        tests/test_main.cpp
        tests/test_token.cpp
        tests/test_framing.cpp
        tests/test_ranges.cpp
        tests/test_mbr_shadow.cpp
        tests/test_control_plane.cpp
    )
    target_link_libraries(opal_tests PRIVATE tcg_opal)
    if(CMAKE_CXX_COMPILER_ID MATCHES "Clang|GNU")
        target_compile_options(opal_tests PRIVATE -Wall -Wextra -Wpedantic)
    endif()
    add_test(NAME opal_tests COMMAND opal_tests)
endif()

if(TCG_OPAL_BUILD_EXAMPLES)
    add_executable(opal_control_demo examples/opal_control_demo.cpp)
    target_link_libraries(opal_control_demo PRIVATE tcg_opal)
    if(CMAKE_CXX_COMPILER_ID MATCHES "Clang|GNU")
        target_compile_options(opal_control_demo PRIVATE -Wall -Wextra -Wpedantic)
    endif()
    add_test(NAME opal_control_demo COMMAND opal_control_demo)
endif()
