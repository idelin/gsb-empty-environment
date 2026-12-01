cmake_minimum_required(VERSION 3.16)
project(w02_5c512bc148 CXX)
set(CMAKE_CXX_STANDARD 17)
set(CMAKE_CXX_STANDARD_REQUIRED ON)
set(CMAKE_CXX_EXTENSIONS OFF)

if(NOT CMAKE_BUILD_TYPE AND NOT CMAKE_CONFIGURATION_TYPES)
  set(CMAKE_BUILD_TYPE Release CACHE STRING "Build type" FORCE)
endif()

# Some sandboxed/harness macOS toolchains ship a trimmed CommandLineTools where
# the /usr/bin/ar and /usr/bin/ranlib xcode shims fail because xcrun and an
# active developer directory are absent. Prefer the real binutils that ship
# with the CommandLineTools in that case. On normal toolchains this block is a
# no-op because the guard only matches the shim paths.
if(APPLE)
  set(_rmp_clt_bin "/Library/Developer/CommandLineTools/usr/bin")
  if(EXISTS "${_rmp_clt_bin}/ar" AND CMAKE_AR MATCHES "^/usr/bin/ar$")
    set(CMAKE_AR "${_rmp_clt_bin}/ar")
    set(CMAKE_AR "${_rmp_clt_bin}/ar" CACHE FILEPATH "Archiver" FORCE)
  endif()
  if(EXISTS "${_rmp_clt_bin}/ranlib" AND CMAKE_RANLIB MATCHES "^/usr/bin/ranlib$")
    set(CMAKE_RANLIB "${_rmp_clt_bin}/ranlib")
    set(CMAKE_RANLIB "${_rmp_clt_bin}/ranlib" CACHE FILEPATH "Ranlib" FORCE)
  endif()
  unset(_rmp_clt_bin)
endif()

# Core RMP audit library: C++17, no third-party dependencies. The strict
# warning set is propagated PUBLIC so any VMM integration target inherits it.
add_library(rmp_audit STATIC
  src/rmp_error.cpp
  src/rmp_entry.cpp
  src/rmp_auditor.cpp
)
add_library(rmp_audit::rmp_audit ALIAS rmp_audit)

target_include_directories(rmp_audit PUBLIC
  $<BUILD_INTERFACE:${CMAKE_CURRENT_SOURCE_DIR}/include>
)

target_compile_options(rmp_audit PUBLIC
  -Wall
  -Wextra
  -Wconversion
  -Werror
)

enable_testing()

add_executable(rmp_audit_tests
  tests/test_rmp_audit.cpp
)
target_link_libraries(rmp_audit_tests PRIVATE rmp_audit)

add_test(NAME rmp_audit_tests COMMAND rmp_audit_tests)

add_executable(rmp_audit_demo
  examples/rmp_audit_demo.cpp
)
target_link_libraries(rmp_audit_demo PRIVATE rmp_audit)

add_test(NAME rmp_audit_demo COMMAND rmp_audit_demo)
