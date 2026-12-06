cmake_minimum_required(VERSION 3.16)

# Environment shim: in some headless toolchain setups /usr/bin/ar and
# /usr/bin/ranlib are xcode-select shims that fail without an active developer
# directory, while the real Command Line Tools binaries exist below. Prefer
# the real archiver when the shim would be selected and the CLT tool exists.
if(APPLE)
  if(EXISTS "/Library/Developer/CommandLineTools/usr/bin/ar")
    set(CMAKE_AR "/Library/Developer/CommandLineTools/usr/bin/ar" CACHE FILEPATH "Archiver" FORCE)
    set(CMAKE_RANLIB "/Library/Developer/CommandLineTools/usr/bin/ranlib"
        CACHE FILEPATH "Ranlib" FORCE)
    # Normal-scope values so generated link.txt rules pick them up even when a
    # previous cache recorded the xcode-select shim under /usr/bin.
    set(CMAKE_AR "/Library/Developer/CommandLineTools/usr/bin/ar")
    set(CMAKE_RANLIB "/Library/Developer/CommandLineTools/usr/bin/ranlib")
  endif()
endif()

project(w07_49e5278da5 CXX)

set(CMAKE_CXX_STANDARD 17)
set(CMAKE_CXX_STANDARD_REQUIRED ON)
set(CMAKE_CXX_EXTENSIONS OFF)

if(NOT CMAKE_BUILD_TYPE AND NOT CMAKE_CONFIGURATION_TYPES)
  set(CMAKE_BUILD_TYPE Release CACHE STRING "Build configuration" FORCE)
endif()

option(CMC_BUILD_TESTS "Build CMC verification unit tests" ON)
option(CMC_BUILD_TOOLS "Build the cmc_tool command line utility" ON)
option(CMC_BUILD_EXAMPLES "Build the RA embedding example" ON)

add_library(cmc_verify STATIC
  src/common.cpp
  src/sha256.cpp
  src/hmac.cpp
  src/oid.cpp
  src/der.cpp
  src/cmc_codec.cpp
  src/cmc_build.cpp
  src/replay.cpp
  src/verifier.cpp
)

target_include_directories(cmc_verify PUBLIC
  ${CMAKE_CURRENT_SOURCE_DIR}/include
)
target_compile_features(cmc_verify PUBLIC cxx_std_17)

if(MSVC)
  target_compile_options(cmc_verify PRIVATE /W4 /permissive-)
else()
  target_compile_options(cmc_verify PRIVATE
    -Wall -Wextra -Wpedantic -Wno-unused-parameter
  )
endif()

set_target_properties(cmc_verify PROPERTIES
  POSITION_INDEPENDENT_CODE ON
  CXX_VISIBILITY_PRESET hidden
)

if(CMC_BUILD_TOOLS)
  add_executable(cmc_tool tools/cmc_tool.cpp)
  target_link_libraries(cmc_tool PRIVATE cmc_verify)
  if(NOT MSVC)
    target_compile_options(cmc_tool PRIVATE -Wall -Wextra -Wpedantic)
  endif()
endif()

if(CMC_BUILD_EXAMPLES)
  add_executable(cmc_example examples/ra_verify_example.cpp)
  target_link_libraries(cmc_example PRIVATE cmc_verify)
  if(NOT MSVC)
    target_compile_options(cmc_example PRIVATE -Wall -Wextra -Wpedantic)
  endif()
endif()

if(CMC_BUILD_TESTS)
  enable_testing()

  add_executable(cmc_tests
    tests/test_main.cpp
    tests/test_crypto.cpp
    tests/test_der.cpp
    tests/test_cmc.cpp
    tests/test_fixtures.cpp
  )
  target_link_libraries(cmc_tests PRIVATE cmc_verify)
  target_compile_definitions(cmc_tests PRIVATE
    CMC_FIXTURE_DIR="${CMAKE_CURRENT_SOURCE_DIR}/tests/fixtures"
  )
  if(NOT MSVC)
    target_compile_options(cmc_tests PRIVATE -Wall -Wextra -Wpedantic)
  endif()

  add_test(NAME cmc_unit_tests COMMAND cmc_tests)

  if(CMC_BUILD_TOOLS)
    add_test(NAME cmc_cli_smoke
      COMMAND /bin/bash ${CMAKE_CURRENT_SOURCE_DIR}/tests/cli_smoke.sh
              $<TARGET_FILE:cmc_tool>
              ${CMAKE_CURRENT_SOURCE_DIR}/tests/fixtures
    )
  endif()
endif()

include(GNUInstallDirs)
install(TARGETS cmc_verify
  ARCHIVE DESTINATION ${CMAKE_INSTALL_LIBDIR}
  LIBRARY DESTINATION ${CMAKE_INSTALL_LIBDIR}
  RUNTIME DESTINATION ${CMAKE_INSTALL_BINDIR}
)
install(DIRECTORY include/cmc_verify
  DESTINATION ${CMAKE_INSTALL_INCLUDEDIR}
)
if(CMC_BUILD_TOOLS)
  install(TARGETS cmc_tool RUNTIME DESTINATION ${CMAKE_INSTALL_BINDIR})
endif()
