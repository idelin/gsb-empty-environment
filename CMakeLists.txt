cmake_minimum_required(VERSION 3.16)

# On some macOS sandbox images the /usr/bin/ar and /usr/bin/ranlib stubs are
# broken because xcode-select has no active developer directory, while the
# real Command Line Tools binaries work when addressed directly. Prefer them
# before project() initializes the archiver.
if(APPLE AND NOT CMAKE_AR)
    if(EXISTS "/Library/Developer/CommandLineTools/usr/bin/ar")
        set(CMAKE_AR "/Library/Developer/CommandLineTools/usr/bin/ar"
            CACHE FILEPATH "Static library archiver" FORCE)
        if(EXISTS "/Library/Developer/CommandLineTools/usr/bin/ranlib")
            set(CMAKE_RANLIB "/Library/Developer/CommandLineTools/usr/bin/ranlib"
                CACHE FILEPATH "Static library indexer" FORCE)
        endif()
    endif()
endif()

project(w05_01ceab6f00 CXX)
set(CMAKE_CXX_STANDARD 17)
set(CMAKE_CXX_STANDARD_REQUIRED ON)
set(CMAKE_CXX_EXTENSIONS OFF)

if(NOT CMAKE_BUILD_TYPE AND NOT CMAKE_CONFIGURATION_TYPES)
  set(CMAKE_BUILD_TYPE Release CACHE STRING "Build type" FORCE)
endif()

add_library(hdf5_audit STATIC
  src/hdf5_audit.cpp
  src/hdf5_audit_c.cpp
)
target_include_directories(hdf5_audit PUBLIC
  $<BUILD_INTERFACE:${CMAKE_CURRENT_SOURCE_DIR}/include>
)
target_compile_options(hdf5_audit PRIVATE -Wall -Wextra)

add_executable(hdf5_audit_cli src/hdf5_audit_cli.cpp)
target_link_libraries(hdf5_audit_cli PRIVATE hdf5_audit)
target_compile_options(hdf5_audit_cli PRIVATE -Wall -Wextra)

enable_testing()

add_executable(hdf5_audit_tests tests/test_hdf5_audit.cpp)
target_link_libraries(hdf5_audit_tests PRIVATE hdf5_audit)
target_compile_options(hdf5_audit_tests PRIVATE -Wall -Wextra)
if(CMAKE_CXX_COMPILER_ID STREQUAL "GNU" AND CMAKE_CXX_COMPILER_VERSION VERSION_LESS 9)
  target_link_libraries(hdf5_audit_tests PRIVATE stdc++fs)
endif()

add_executable(hdf5_audit_fuzz tests/fuzz_driver.cpp)
target_link_libraries(hdf5_audit_fuzz PRIVATE hdf5_audit)
target_compile_options(hdf5_audit_fuzz PRIVATE -Wall -Wextra)
if(CMAKE_CXX_COMPILER_ID STREQUAL "GNU" AND CMAKE_CXX_COMPILER_VERSION VERSION_LESS 9)
  target_link_libraries(hdf5_audit_fuzz PRIVATE stdc++fs)
endif()

add_test(NAME unit_tests COMMAND hdf5_audit_tests)
set_tests_properties(unit_tests PROPERTIES TIMEOUT 120)

set(HDF5_FIXTURE_DIR ${CMAKE_BINARY_DIR}/fixtures)
add_test(NAME dump_fixtures
  COMMAND hdf5_audit_tests --dump-fixtures ${HDF5_FIXTURE_DIR})

add_test(NAME cli_normal_accepted
  COMMAND hdf5_audit_cli ${HDF5_FIXTURE_DIR}/normal_classic.h5)
set_tests_properties(cli_normal_accepted PROPERTIES DEPENDS dump_fixtures)

add_test(NAME cli_cycle_rejected
  COMMAND hdf5_audit_cli ${HDF5_FIXTURE_DIR}/cont_cycle_ab.h5)
set_tests_properties(cli_cycle_rejected
  PROPERTIES DEPENDS dump_fixtures WILL_FAIL TRUE)

add_test(NAME cli_magic_rejected
  COMMAND hdf5_audit_cli ${HDF5_FIXTURE_DIR}/no_magic.h5)
set_tests_properties(cli_magic_rejected
  PROPERTIES DEPENDS dump_fixtures WILL_FAIL TRUE)
