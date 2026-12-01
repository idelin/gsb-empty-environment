cmake_minimum_required(VERSION 3.16)
project(w02_9adc9757b5 CXX)
set(CMAKE_CXX_STANDARD 17)
set(CMAKE_CXX_STANDARD_REQUIRED ON)
set(CMAKE_CXX_EXTENSIONS OFF)

# In some macOS harnesses /usr/bin/ar is an xcode-select shim that fails when
# the active developer directory is missing, while the real binutils ship in
# the Command Line Tools tree (the same tree as the clang used here). Prefer
# those absolute paths when present.
if(APPLE)
  find_program(PDFSEC_CLANG_AR NAMES ar
    PATHS /Library/Developer/CommandLineTools/usr/bin NO_DEFAULT_PATH)
  if(PDFSEC_CLANG_AR)
    set(CMAKE_AR "${PDFSEC_CLANG_AR}" CACHE FILEPATH "Archiver" FORCE)
    find_program(PDFSEC_CLANG_RANLIB NAMES ranlib
      PATHS /Library/Developer/CommandLineTools/usr/bin NO_DEFAULT_PATH)
    if(PDFSEC_CLANG_RANLIB)
      set(CMAKE_RANLIB "${PDFSEC_CLANG_RANLIB}" CACHE FILEPATH "Ranlib" FORCE)
    endif()
  endif()
endif()

if(NOT CMAKE_BUILD_TYPE AND NOT CMAKE_CONFIGURATION_TYPES)
  set(CMAKE_BUILD_TYPE Release CACHE STRING "Build type" FORCE)
endif()

option(PDFSEC_BUILD_TESTS "Build pdfsec unit tests" ON)
option(PDFSEC_BUILD_TOOLS "Build pdfsec CLI and fixture generator" ON)

set(PDFSEC_STRICT_WARNINGS -Wall -Wextra -Wconversion -Werror)

# Zero-dependency static library: PDF structure / incremental-update
# security verification. PKCS#7 verification is injected via callback.
add_library(pdfsec STATIC
  src/pdf_parser.cpp
  src/signature_check.cpp
  src/shadow_audit.cpp
  src/pdf_verifier.cpp
)
add_library(pdfsec::pdfsec ALIAS pdfsec)
target_include_directories(pdfsec PUBLIC
  $<BUILD_INTERFACE:${CMAKE_CURRENT_SOURCE_DIR}/include>
)
set_target_properties(pdfsec PROPERTIES POSITION_INDEPENDENT_CODE ON)
target_compile_options(pdfsec PRIVATE ${PDFSEC_STRICT_WARNINGS})

if(PDFSEC_BUILD_TOOLS)
  add_executable(pdfsec_cli tools/pdfsec_cli.cpp)
  target_link_libraries(pdfsec_cli PRIVATE pdfsec)
  target_compile_options(pdfsec_cli PRIVATE ${PDFSEC_STRICT_WARNINGS})

  add_executable(pdfsec_make_fixtures
    tools/make_fixtures.cpp
    tests/pdf_fixture.cpp
  )
  target_include_directories(pdfsec_make_fixtures PRIVATE
    ${CMAKE_CURRENT_SOURCE_DIR}/tests)
  target_link_libraries(pdfsec_make_fixtures PRIVATE pdfsec)
  target_compile_options(pdfsec_make_fixtures PRIVATE ${PDFSEC_STRICT_WARNINGS})
endif()

if(PDFSEC_BUILD_TESTS)
  enable_testing()
  add_executable(pdfsec_tests
    tests/test_runner.cpp
    tests/pdf_fixture.cpp
    tests/test_revisions.cpp
    tests/test_byte_range.cpp
    tests/test_shadow.cpp
    tests/test_api.cpp
  )
  target_include_directories(pdfsec_tests PRIVATE
    ${CMAKE_CURRENT_SOURCE_DIR}/tests)
  target_link_libraries(pdfsec_tests PRIVATE pdfsec)
  target_compile_options(pdfsec_tests PRIVATE ${PDFSEC_STRICT_WARNINGS})
  add_test(NAME pdfsec_unit_tests COMMAND pdfsec_tests)
endif()
