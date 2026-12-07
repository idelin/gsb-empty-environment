cmake_minimum_required(VERSION 3.16)
project(w08_d98f7d5ab3 CXX)
set(CMAKE_CXX_STANDARD 17)
set(CMAKE_CXX_STANDARD_REQUIRED ON)
set(CMAKE_CXX_EXTENSIONS OFF)

# In some headless macOS sandboxes /usr/bin/ar and /usr/bin/ranlib are
# xcode-select shims that fail without an active developer directory.
# Prefer the Command Line Tools binutils when present (no-op on other
# platforms or when the default toolchain works).
if(APPLE)
  if(EXISTS "/Library/Developer/CommandLineTools/usr/bin/ar")
    set(CMAKE_AR "/Library/Developer/CommandLineTools/usr/bin/ar"
        CACHE FILEPATH "Archiver" FORCE)
  endif()
  if(EXISTS "/Library/Developer/CommandLineTools/usr/bin/ranlib")
    set(CMAKE_RANLIB "/Library/Developer/CommandLineTools/usr/bin/ranlib"
        CACHE FILEPATH "Ranlib" FORCE)
  endif()
endif()

if(NOT CMAKE_BUILD_TYPE AND NOT CMAKE_CONFIGURATION_TYPES)
  set(CMAKE_BUILD_TYPE Release CACHE STRING "Build type" FORCE)
endif()

add_library(avb_audit STATIC
  src/avb_audit.cpp
)
target_include_directories(avb_audit PUBLIC
  ${CMAKE_CURRENT_SOURCE_DIR}/include
)
if(CMAKE_CXX_COMPILER_ID MATCHES "Clang|GNU")
  target_compile_options(avb_audit PRIVATE -Wall -Wextra -Wpedantic -Wshadow)
endif()

enable_testing()

add_executable(avb_audit_tests
  tests/sha256.cpp
  tests/vbmeta_fixture.cpp
  tests/test_avb_audit.cpp
)
target_link_libraries(avb_audit_tests PRIVATE avb_audit)
if(CMAKE_CXX_COMPILER_ID MATCHES "Clang|GNU")
  target_compile_options(avb_audit_tests PRIVATE -Wall -Wextra -Wpedantic -Wshadow)
endif()

add_test(NAME avb_audit_unit_tests COMMAND avb_audit_tests)
