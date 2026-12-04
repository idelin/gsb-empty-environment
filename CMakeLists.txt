cmake_minimum_required(VERSION 3.16)

# Some sandbox/CI images expose the Xcode shims under /usr/bin (clang++, ar,
# ranlib, make) which fail without an active GUI session even though the real
# Command Line Tools toolchain is installed (and xcrun may be absent).  Pin
# the real binaries BEFORE project() so compiler detection and archive rules
# never select the shims.  On other platforms these blocks are no-ops, and an
# explicit -DCMAKE_CXX_COMPILER=... on the command line is respected.
if(NOT CMAKE_CXX_COMPILER AND
   EXISTS "/Library/Developer/CommandLineTools/usr/bin/clang++")
    set(CMAKE_CXX_COMPILER "/Library/Developer/CommandLineTools/usr/bin/clang++"
        CACHE FILEPATH "C++ compiler" FORCE)
endif()
if(EXISTS "/Library/Developer/CommandLineTools/usr/bin/ar")
    if(NOT CMAKE_AR OR CMAKE_AR STREQUAL "ar" OR
       CMAKE_AR MATCHES "^(/usr/bin/ar|.*/bin/ar)$")
        set(CMAKE_AR "/Library/Developer/CommandLineTools/usr/bin/ar"
            CACHE FILEPATH "Archiver" FORCE)
    endif()
endif()
if(EXISTS "/Library/Developer/CommandLineTools/usr/bin/ranlib")
    if(NOT CMAKE_RANLIB OR CMAKE_RANLIB STREQUAL "ranlib" OR
       CMAKE_RANLIB MATCHES "^/usr/bin/ranlib$")
        set(CMAKE_RANLIB "/Library/Developer/CommandLineTools/usr/bin/ranlib"
            CACHE FILEPATH "Ranlib" FORCE)
    endif()
endif()

project(w05_2c6675bab3 CXX)

set(CMAKE_CXX_STANDARD 17)
set(CMAKE_CXX_STANDARD_REQUIRED ON)
set(CMAKE_CXX_EXTENSIONS OFF)

if(NOT CMAKE_BUILD_TYPE AND NOT CMAKE_CONFIGURATION_TYPES)
    set(CMAKE_BUILD_TYPE Release CACHE STRING "Build type" FORCE)
endif()

add_library(pst_ndb STATIC
    src/ndb_validator.cpp
)
target_include_directories(pst_ndb PUBLIC
    ${CMAKE_CURRENT_SOURCE_DIR}/include
)
target_include_directories(pst_ndb PRIVATE
    ${CMAKE_CURRENT_SOURCE_DIR}/src
)
if(CMAKE_CXX_COMPILER_ID MATCHES "Clang|GNU")
    target_compile_options(pst_ndb PRIVATE
        -Wall -Wextra -Wpedantic -Wshadow -Wconversion
    )
endif()

add_executable(pst_ndb_check src/cli.cpp)
target_link_libraries(pst_ndb_check PRIVATE pst_ndb)
if(CMAKE_CXX_COMPILER_ID MATCHES "Clang|GNU")
    target_compile_options(pst_ndb_check PRIVATE -Wall -Wextra -Wpedantic)
endif()

add_executable(pst_ndb_gen_samples tools/gen_samples.cpp)
target_include_directories(pst_ndb_gen_samples PRIVATE
    ${CMAKE_CURRENT_SOURCE_DIR}/src
    ${CMAKE_CURRENT_SOURCE_DIR}/tests
)
if(CMAKE_CXX_COMPILER_ID MATCHES "Clang|GNU")
    target_compile_options(pst_ndb_gen_samples PRIVATE -Wall -Wextra -Wpedantic)
endif()

enable_testing()

add_executable(pst_ndb_tests
    tests/test_ndb_validator.cpp
)
target_link_libraries(pst_ndb_tests PRIVATE pst_ndb)
target_include_directories(pst_ndb_tests PRIVATE
    ${CMAKE_CURRENT_SOURCE_DIR}/src
    ${CMAKE_CURRENT_SOURCE_DIR}/tests
)
target_compile_definitions(pst_ndb_tests PRIVATE
    PST_TEST_BINARY_DIR="${CMAKE_BINARY_DIR}"
)
if(CMAKE_CXX_COMPILER_ID MATCHES "Clang|GNU")
    target_compile_options(pst_ndb_tests PRIVATE
        -Wall -Wextra -Wpedantic -Wshadow
    )
endif()

add_test(NAME pst_ndb_unit_tests
    COMMAND pst_ndb_tests
    WORKING_DIRECTORY ${CMAKE_BINARY_DIR}
)
add_test(NAME pst_ndb_cli_help
    COMMAND pst_ndb_check --help
)
