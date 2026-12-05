cmake_minimum_required(VERSION 3.16)

# On some macOS setups /usr/bin/ar is an xcode-select shim that fails when no
# developer directory is active. Prefer the real CommandLineTools archiver when
# present; user-supplied -DCMAKE_AR always wins.
if(APPLE AND NOT CMAKE_AR)
    if(EXISTS "/Library/Developer/CommandLineTools/usr/bin/ar")
        set(CMAKE_AR "/Library/Developer/CommandLineTools/usr/bin/ar"
            CACHE FILEPATH "Static archive tool" FORCE)
        set(CMAKE_RANLIB "/Library/Developer/CommandLineTools/usr/bin/ranlib"
            CACHE FILEPATH "Static archive index tool" FORCE)
    endif()
endif()

project(w06_efbcc4af04 CXX)

set(CMAKE_CXX_STANDARD 17)
set(CMAKE_CXX_STANDARD_REQUIRED ON)
set(CMAKE_CXX_EXTENSIONS OFF)

if(NOT CMAKE_BUILD_TYPE AND NOT CMAKE_CONFIGURATION_TYPES)
    set(CMAKE_BUILD_TYPE Release CACHE STRING "Build type" FORCE)
endif()

# Zero-warning policy for the whole project under the required flags.
add_compile_options(-Wall -Wextra -Werror)

# Embeddable detection library (public header in include/).
add_library(bfsdetect STATIC
    src/bfs_detect.cpp
)
target_include_directories(bfsdetect PUBLIC
    ${CMAKE_CURRENT_SOURCE_DIR}/include
)
target_include_directories(bfsdetect PRIVATE
    ${CMAKE_CURRENT_SOURCE_DIR}/src
)

# Reusable in-memory image generator shared by tests and the fixture tool.
add_library(bfs_image_builder STATIC
    tests/bfs_image_builder.cpp
)
target_include_directories(bfs_image_builder PUBLIC
    ${CMAKE_CURRENT_SOURCE_DIR}/tests
)
target_include_directories(bfs_image_builder PRIVATE
    ${CMAKE_CURRENT_SOURCE_DIR}/src
)

# Command-line scanner.
add_executable(bfs_scan tools/bfs_scan.cpp)
target_link_libraries(bfs_scan PRIVATE bfsdetect)

# Minimal embedding example.
add_executable(bfs_embed_example examples/embed_example.cpp)
target_link_libraries(bfs_embed_example PRIVATE bfsdetect)

# Fixture writer.
add_executable(bfs_fixtures tools/bfs_fixtures.cpp)
target_link_libraries(bfs_fixtures PRIVATE bfs_image_builder)

# Self-contained test suite (no external test framework).
add_executable(bfs_tests
    tests/test_bfs_detect.cpp
)
target_link_libraries(bfs_tests PRIVATE bfsdetect bfs_image_builder)

enable_testing()
add_test(NAME bfs_suite COMMAND bfs_tests)

# Convenience: generate fixtures and smoke-test the CLI after building.
add_custom_target(bfs_smoke
    COMMAND $<TARGET_FILE:bfs_fixtures> ${CMAKE_BINARY_DIR}/fixtures
    COMMAND $<TARGET_FILE:bfs_scan> ${CMAKE_BINARY_DIR}/fixtures/valid.bfs
    WORKING_DIRECTORY ${CMAKE_BINARY_DIR}
    DEPENDS bfs_fixtures bfs_scan
    COMMENT "Generating fixtures and scanning the valid image"
)
