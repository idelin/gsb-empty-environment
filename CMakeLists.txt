cmake_minimum_required(VERSION 3.16)
# Some macOS provisioned environments ship /usr/bin/ar and /usr/bin/ranlib as
# xcode-select/xcrun shims that fail when no active developer directory is
# configured (and the trimmed Command Line Tools may lack xcrun). Prefer the
# real archiver shipped with the Command Line Tools. Command-line
# -DCMAKE_AR=... / -DCMAKE_RANLIB=... always take precedence.
# This must run before project() so archiver detection picks the real binary.
if(APPLE AND NOT DEFINED CMAKE_AR)
  if(EXISTS "/Library/Developer/CommandLineTools/usr/bin/ar")
    set(CMAKE_AR "/Library/Developer/CommandLineTools/usr/bin/ar"
        CACHE FILEPATH "Static archiver" FORCE)
  endif()
endif()
if(APPLE AND NOT DEFINED CMAKE_RANLIB)
  if(EXISTS "/Library/Developer/CommandLineTools/usr/bin/ranlib")
    set(CMAKE_RANLIB "/Library/Developer/CommandLineTools/usr/bin/ranlib"
        CACHE FILEPATH "Archive indexer" FORCE)
  endif()
endif()

project(w02_d8dc94988a CXX)

set(CMAKE_CXX_STANDARD 17)
set(CMAKE_CXX_STANDARD_REQUIRED ON)
set(CMAKE_CXX_EXTENSIONS OFF)

if(NOT CMAKE_BUILD_TYPE AND NOT CMAKE_CONFIGURATION_TYPES)
  set(CMAKE_BUILD_TYPE Release CACHE STRING "Build type" FORCE)
endif()

# Exact warning gate required by the task: zero warnings under these flags.
set(EPT_STRICT_FLAGS
    -std=c++17
    -Wall
    -Wextra
    -Wconversion
    -Werror)

# ---------------------------------------------------------------------------
# Core embeddable static library (no external dependencies).
# ---------------------------------------------------------------------------
add_library(ept_verifier STATIC
    src/ept_verifier.cpp)

add_library(eptv::ept_verifier ALIAS ept_verifier)

target_include_directories(ept_verifier PUBLIC
    ${CMAKE_CURRENT_SOURCE_DIR}/include)
target_compile_features(ept_verifier PUBLIC cxx_std_17)
target_compile_options(ept_verifier PRIVATE ${EPT_STRICT_FLAGS})

# Position-independent code so the static archive can be linked into a VMM
# shared object if desired.
set_target_properties(ept_verifier PROPERTIES POSITION_INDEPENDENT_CODE ON)

# ---------------------------------------------------------------------------
# Unit tests (self-contained minimal runner, no third-party framework).
# ---------------------------------------------------------------------------
option(EPT_VERIFIER_BUILD_TESTS "Build ept_verifier unit tests" ON)

if(EPT_VERIFIER_BUILD_TESTS)
  enable_testing()

  add_executable(ept_tests
      tests/test_ept_verifier.cpp)
  target_link_libraries(ept_tests PRIVATE ept_verifier)
  target_compile_options(ept_tests PRIVATE ${EPT_STRICT_FLAGS})

  add_test(NAME ept_unit_tests
      COMMAND ept_tests)

  # Also run the embedding example as a smoke test.
  add_executable(ept_example
      examples/embed_example.cpp)
  target_link_libraries(ept_example PRIVATE ept_verifier)
  target_compile_options(ept_example PRIVATE ${EPT_STRICT_FLAGS})

  add_test(NAME ept_embed_example
      COMMAND ept_example)
endif()
