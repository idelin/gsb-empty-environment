cmake_minimum_required(VERSION 3.16)

# On some macOS setups the default /usr/bin/ar is an xcode-select shim that
# fails when no active developer directory is configured.  Prefer the real
# Command Line Tools archiver when it is present and the caller has not
# supplied CMAKE_AR explicitly.  No-op on other platforms.
if(APPLE AND NOT DEFINED CMAKE_AR)
    if(EXISTS "/Library/Developer/CommandLineTools/usr/bin/ar")
        set(CMAKE_AR "/Library/Developer/CommandLineTools/usr/bin/ar"
            CACHE FILEPATH "Archiver" FORCE)
        if(EXISTS "/Library/Developer/CommandLineTools/usr/bin/ranlib")
            set(CMAKE_RANLIB "/Library/Developer/CommandLineTools/usr/bin/ranlib"
                CACHE FILEPATH "Ranlib" FORCE)
        endif()
    endif()
endif()

project(w02_c2841d9b20 CXX)

set(CMAKE_CXX_STANDARD 17)
set(CMAKE_CXX_STANDARD_REQUIRED ON)
set(CMAKE_CXX_EXTENSIONS OFF)

include(CTest)

# RFC 5280 Name Constraints verification library (static, no external deps).
add_library(name_constraints STATIC
    src/name_constraints.cpp
)
add_library(name_constraints::name_constraints ALIAS name_constraints)

target_include_directories(name_constraints PUBLIC
    "${CMAKE_CURRENT_SOURCE_DIR}/include"
)

# Required strict build flags for the library.
target_compile_options(name_constraints PRIVATE
    -std=c++17
    -Wall
    -Wextra
    -Wconversion
    -Werror
)

function(ncv_apply_strict_flags target_name)
    target_compile_options("${target_name}" PRIVATE
        -std=c++17
        -Wall
        -Wextra
        -Wconversion
        -Werror
    )
endfunction()

if(BUILD_TESTING)
    add_executable(test_core tests/test_core.cpp)
    target_link_libraries(test_core PRIVATE name_constraints)
    ncv_apply_strict_flags(test_core)
    add_test(NAME name_constraints_core
             COMMAND test_core
             WORKING_DIRECTORY "${CMAKE_CURRENT_SOURCE_DIR}")

    add_executable(test_der tests/test_der.cpp)
    target_link_libraries(test_der PRIVATE name_constraints)
    target_compile_definitions(test_der PRIVATE
        NCV_SOURCE_DIR="${CMAKE_CURRENT_SOURCE_DIR}"
    )
    ncv_apply_strict_flags(test_der)
    add_test(NAME name_constraints_der
             COMMAND test_der
             WORKING_DIRECTORY "${CMAKE_CURRENT_SOURCE_DIR}")

    add_executable(ncv_example examples/basic_usage.cpp)
    target_link_libraries(ncv_example PRIVATE name_constraints)
    ncv_apply_strict_flags(ncv_example)
endif()
