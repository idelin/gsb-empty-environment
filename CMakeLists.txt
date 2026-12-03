cmake_minimum_required(VERSION 3.16)
project(scepauth LANGUAGES CXX)

# scepauth: zero-third-party-dependency C++17 SCEP (RFC 8894)
# registration authentication library for an RA host.
set(CMAKE_CXX_STANDARD 17)
set(CMAKE_CXX_STANDARD_REQUIRED ON)
set(CMAKE_CXX_EXTENSIONS OFF)

# On this macOS host the PATH `ar`/`ranlib` are xcode-select shims that fail
# when no active Xcode/CLT developer directory is selected.  Prefer the real
# archiver shipped inside the Command Line Tools; elsewhere the PATH tools
# are used as usual.
if(APPLE)
  set(_SCEPAUTH_CLT_BIN "/Library/Developer/CommandLineTools/usr/bin")
  if(EXISTS "${_SCEPAUTH_CLT_BIN}/ar")
    set(CMAKE_AR "${_SCEPAUTH_CLT_BIN}/ar" CACHE FILEPATH "Static library archiver" FORCE)
  endif()
  if(EXISTS "${_SCEPAUTH_CLT_BIN}/ranlib")
    set(CMAKE_RANLIB "${_SCEPAUTH_CLT_BIN}/ranlib" CACHE FILEPATH "Static library ranlib" FORCE)
  endif()
  unset(_SCEPAUTH_CLT_BIN)
endif()

if(NOT CMAKE_BUILD_TYPE AND NOT CMAKE_CONFIGURATION_TYPES)
  set(CMAKE_BUILD_TYPE Release CACHE STRING "Build type" FORCE)
endif()

option(SCEPAUTH_BUILD_TESTS "Build the scepauth C++17 unit tests" ON)

add_library(scepauth STATIC
  src/common.cpp
  src/der.cpp
  src/x509.cpp
  src/csr.cpp
  src/pki.cpp
  src/service.cpp
)

target_include_directories(scepauth PUBLIC
  ${CMAKE_CURRENT_SOURCE_DIR}/include
)

if(CMAKE_CXX_COMPILER_ID MATCHES "Clang|GNU")
  target_compile_options(scepauth PRIVATE
    -Wall -Wextra -Wpedantic -Wshadow -Wconversion
  )
endif()

# The library is intentionally dependency-free: no OpenSSL / Boost / etc.
# Digest and signature verification are injected through scep::CryptoCallbacks.

if(SCEPAUTH_BUILD_TESTS)
  enable_testing()

  add_executable(scep_auth_tests
    tests/scep_test.cpp
    tests/test_basic.cpp
    tests/test_enrollment.cpp
    tests/test_poll.cpp
    tests/test_renewal.cpp
  )
  target_link_libraries(scep_auth_tests PRIVATE scepauth)
  target_include_directories(scep_auth_tests PRIVATE
    ${CMAKE_CURRENT_SOURCE_DIR}/tests
  )
  if(CMAKE_CXX_COMPILER_ID MATCHES "Clang|GNU")
    target_compile_options(scep_auth_tests PRIVATE
      -Wall -Wextra -Wpedantic
    )
  endif()

  add_test(
    NAME scep_auth_unit_tests
    COMMAND $<TARGET_FILE:scep_auth_tests>
  )

  # A smoke test that exercises the public umbrella header compile path.
  add_executable(scep_smoke examples/smoke.cpp)
  target_link_libraries(scep_smoke PRIVATE scepauth)
  if(CMAKE_CXX_COMPILER_ID MATCHES "Clang|GNU")
    target_compile_options(scep_smoke PRIVATE -Wall -Wextra -Wpedantic)
  endif()
endif()
