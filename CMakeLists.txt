cmake_minimum_required(VERSION 3.16)

# Some macOS CI images have /usr/bin/ar behind a broken xcode-select shim.
# Prefer the standalone CommandLineTools archive tools unless the caller
# explicitly selected another archiver.
if(APPLE)
    if(NOT CMAKE_AR AND EXISTS
       "/Library/Developer/CommandLineTools/usr/bin/ar")
        set(CMAKE_AR
            "/Library/Developer/CommandLineTools/usr/bin/ar"
            CACHE FILEPATH "Static library archiver")
    endif()
    if(NOT CMAKE_RANLIB AND EXISTS
       "/Library/Developer/CommandLineTools/usr/bin/ranlib")
        set(CMAKE_RANLIB
            "/Library/Developer/CommandLineTools/usr/bin/ranlib"
            CACHE FILEPATH "Static library indexer")
    endif()
endif()

project(w02_bdbcc22948 LANGUAGES CXX)

set(CMAKE_CXX_STANDARD 17)
set(CMAKE_CXX_STANDARD_REQUIRED ON)
set(CMAKE_CXX_EXTENSIONS OFF)

function(enable_strict_warnings target)
    if(MSVC)
        target_compile_options(${target} PRIVATE /W4 /WX /utf-8)
    else()
        target_compile_options(${target} PRIVATE
            -Wall -Wextra -Wconversion -Werror)
    endif()
endfunction()

add_library(rfc5280_policy STATIC src/valid_policy_tree.cpp)
target_include_directories(rfc5280_policy
    PUBLIC
        ${CMAKE_CURRENT_SOURCE_DIR}/include
)
enable_strict_warnings(rfc5280_policy)

add_library(rfc5280::policy ALIAS rfc5280_policy)

enable_testing()

add_executable(valid_policy_tree_tests tests/valid_policy_tree_test.cpp)
target_link_libraries(valid_policy_tree_tests PRIVATE rfc5280_policy)
enable_strict_warnings(valid_policy_tree_tests)

add_test(NAME valid_policy_tree_tests
         COMMAND valid_policy_tree_tests)
