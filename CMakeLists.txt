cmake_minimum_required(VERSION 3.16)
project(w03_5f79d23248 CXX)

# On some macOS forensic build hosts the /usr/bin/ar and /usr/bin/ranlib
# stubs are the Xcode-select shims and fail without an active Xcode/CLT
# developer directory.  Prefer the real Command Line Tools archiver when
# it is present; on Linux/other hosts the normal PATH tools are used.
if(APPLE)
    set(_jfs_clt_bin "/Library/Developer/CommandLineTools/usr/bin")
    if(EXISTS "${_jfs_clt_bin}/ar" AND
       (NOT CMAKE_AR OR CMAKE_AR STREQUAL "/usr/bin/ar"))
        set(CMAKE_AR "${_jfs_clt_bin}/ar" CACHE FILEPATH "Archiver" FORCE)
    endif()
    if(EXISTS "${_jfs_clt_bin}/ranlib" AND
       (NOT CMAKE_RANLIB OR CMAKE_RANLIB STREQUAL "/usr/bin/ranlib"))
        set(CMAKE_RANLIB "${_jfs_clt_bin}/ranlib" CACHE FILEPATH "Ranlib" FORCE)
    endif()
endif()

set(CMAKE_CXX_STANDARD 17)
set(CMAKE_CXX_STANDARD_REQUIRED ON)
set(CMAKE_CXX_EXTENSIONS OFF)

if(NOT CMAKE_BUILD_TYPE AND NOT CMAKE_CONFIGURATION_TYPES)
    set(CMAKE_BUILD_TYPE Release CACHE STRING "Build type" FORCE)
endif()

option(JFSVERIFY_BUILD_TESTS "Build the JFS verification unit tests" ON)

add_library(jfsverify STATIC
    src/byte_image.cpp
    src/diagnostics.cpp
    src/superblock.cpp
    src/xad.cpp
    src/xtree.cpp
    src/dmap.cpp
    src/verifier.cpp
)

target_include_directories(jfsverify PUBLIC
    ${CMAKE_CURRENT_SOURCE_DIR}/include
)

if(CMAKE_CXX_COMPILER_ID MATCHES "GNU|Clang|AppleClang")
    target_compile_options(jfsverify PRIVATE
        -Wall -Wextra -Wpedantic -Wshadow -Wconversion
    )
endif()

add_executable(jfsverify_cli src/cli_main.cpp)
target_link_libraries(jfsverify_cli PRIVATE jfsverify)
if(CMAKE_CXX_COMPILER_ID MATCHES "GNU|Clang|AppleClang")
    target_compile_options(jfsverify_cli PRIVATE -Wall -Wextra -Wpedantic)
endif()

if(JFSVERIFY_BUILD_TESTS)
    enable_testing()

    add_executable(jfsverify_tests
        tests/test_main.cpp
        tests/test_superblock.cpp
        tests/test_xtree.cpp
        tests/test_dmap.cpp
        tests/test_end_to_end.cpp
    )

    target_include_directories(jfsverify_tests PRIVATE
        ${CMAKE_CURRENT_SOURCE_DIR}/include
        ${CMAKE_CURRENT_SOURCE_DIR}/tests
    )
    target_link_libraries(jfsverify_tests PRIVATE jfsverify)

    if(CMAKE_CXX_COMPILER_ID MATCHES "GNU|Clang|AppleClang")
        target_compile_options(jfsverify_tests PRIVATE
            -Wall -Wextra -Wpedantic -Wshadow
        )
    endif()

    add_test(NAME jfsverify_unit_tests
             COMMAND jfsverify_tests)

    add_test(NAME jfsverify_cli_help
             COMMAND jfsverify_cli --help)

    set_tests_properties(jfsverify_cli_help PROPERTIES
        PASS_REGULAR_EXPRESSION "jfsverify"
    )
endif()
