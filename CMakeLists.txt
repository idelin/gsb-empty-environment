cmake_minimum_required(VERSION 3.16)
# Some macOS harness images expose the compiler through symlinks but leave
# PATH's `ar`/`ranlib` as the xcode-select shim, which fails without an active
# developer directory. Prefer the real archiver shipped with the Command Line
# Tools when present; on Linux/other platforms the default binutils is used.
if(CMAKE_HOST_APPLE)
    if(EXISTS "/Library/Developer/CommandLineTools/usr/bin/ar")
        set(CMAKE_AR "/Library/Developer/CommandLineTools/usr/bin/ar"
            CACHE FILEPATH "Archiver for static libraries" FORCE)
    endif()
    if(EXISTS "/Library/Developer/CommandLineTools/usr/bin/ranlib")
        set(CMAKE_RANLIB "/Library/Developer/CommandLineTools/usr/bin/ranlib"
            CACHE FILEPATH "Ranlib for static libraries" FORCE)
    endif()
endif()

project(w04_901ca29a3d CXX)

set(CMAKE_CXX_STANDARD 17)
set(CMAKE_CXX_STANDARD_REQUIRED ON)
set(CMAKE_CXX_EXTENSIONS OFF)

if(NOT CMAKE_BUILD_TYPE AND NOT CMAKE_CONFIGURATION_TYPES)
    set(CMAKE_BUILD_TYPE Debug CACHE STRING "Build type" FORCE)
endif()

# ---- Core library: pure C++17 standard library, zero external deps -------
add_library(kmip_guard STATIC
    src/ttlv.cpp
    src/types.cpp
    src/state_machine.cpp
    src/policy.cpp
    src/auth.cpp
    src/key_store.cpp
    src/batch.cpp
    src/message_codec.cpp
)
add_library(kmip_guard::kmip_guard ALIAS kmip_guard)

target_include_directories(kmip_guard PUBLIC
    $<BUILD_INTERFACE:${CMAKE_CURRENT_SOURCE_DIR}/include>
)

if(CMAKE_CXX_COMPILER_ID MATCHES "Clang|GNU|AppleClang")
    target_compile_options(kmip_guard PRIVATE
        -Wall -Wextra -Wpedantic -Wshadow -Wconversion
    )
endif()

# ---- Tests (tiny built-in harness, no third-party framework) ---------------
enable_testing()

add_executable(kmip_guard_tests
    tests/test_main.cpp
    tests/test_ttlv.cpp
    tests/test_state.cpp
    tests/test_policy.cpp
    tests/test_rekey.cpp
    tests/test_batch.cpp
    tests/test_message.cpp
)
target_link_libraries(kmip_guard_tests PRIVATE kmip_guard::kmip_guard)
if(CMAKE_CXX_COMPILER_ID MATCHES "Clang|GNU|AppleClang")
    target_compile_options(kmip_guard_tests PRIVATE
        -Wall -Wextra -Wpedantic -Wshadow
    )
endif()

add_test(NAME kmip_guard_all COMMAND kmip_guard_tests)
add_test(NAME kmip_guard_ttlv COMMAND kmip_guard_tests ttlv)
add_test(NAME kmip_guard_state COMMAND kmip_guard_tests state)
add_test(NAME kmip_guard_policy COMMAND kmip_guard_tests policy)
add_test(NAME kmip_guard_rekey COMMAND kmip_guard_tests rekey)
add_test(NAME kmip_guard_batch COMMAND kmip_guard_tests batch)
add_test(NAME kmip_guard_message COMMAND kmip_guard_tests message)

# ---- End-to-end gateway demo ------------------------------------------------
add_executable(kmip_demo examples/gateway_demo.cpp)
target_link_libraries(kmip_demo PRIVATE kmip_guard::kmip_guard)
if(CMAKE_CXX_COMPILER_ID MATCHES "Clang|GNU|AppleClang")
    target_compile_options(kmip_demo PRIVATE -Wall -Wextra -Wpedantic)
endif()

# ---- Install (headers + static library) ------------------------------------
include(GNUInstallDirs)
install(TARGETS kmip_guard
    ARCHIVE DESTINATION ${CMAKE_INSTALL_LIBDIR}
    LIBRARY DESTINATION ${CMAKE_INSTALL_LIBDIR}
    RUNTIME DESTINATION ${CMAKE_INSTALL_BINDIR})
install(DIRECTORY include/kmip_guard
    DESTINATION ${CMAKE_INSTALL_INCLUDEDIR})
