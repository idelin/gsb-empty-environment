cmake_minimum_required(VERSION 3.16)

# In sandboxed macOS environments /usr/bin/ar can be an xcode-select shim
# that fails when the active developer directory cannot be resolved. Prefer
# the real archiver shipped with the Command Line Tools / Xcode toolchain.
if(APPLE AND NOT CMAKE_AR)
  foreach(_heif_ar_candidate
      "/Library/Developer/CommandLineTools/usr/bin/ar"
      "/Applications/Xcode.app/Contents/Developer/Toolchains/XcodeDefault.xctoolchain/usr/bin/ar")
    if(EXISTS "${_heif_ar_candidate}")
      set(CMAKE_AR "${_heif_ar_candidate}" CACHE FILEPATH "Static archive tool" FORCE)
      get_filename_component(_heif_tool_dir "${_heif_ar_candidate}" DIRECTORY)
      if(EXISTS "${_heif_tool_dir}/ranlib")
        set(CMAKE_RANLIB "${_heif_tool_dir}/ranlib" CACHE FILEPATH "Archive index tool" FORCE)
      endif()
      break()
    endif()
  endforeach()
endif()

project(heif_guard CXX)

set(CMAKE_CXX_STANDARD 17)
set(CMAKE_CXX_STANDARD_REQUIRED ON)
set(CMAKE_CXX_EXTENSIONS OFF)

if(NOT CMAKE_BUILD_TYPE AND NOT CMAKE_CONFIGURATION_TYPES)
  set(CMAKE_BUILD_TYPE RelWithDebInfo CACHE STRING "Build type" FORCE)
endif()

enable_testing()

option(HEIF_GUARD_BUILD_TESTS "Build the self-contained unit test suite" ON)
option(HEIF_GUARD_BUILD_TOOLS "Build the CLI scanner and fixture generator" ON)
option(HEIF_GUARD_ENABLE_SANITIZERS "Build with AddressSanitizer + UndefinedBehaviorSanitizer" OFF)

if(HEIF_GUARD_ENABLE_SANITIZERS)
  add_compile_options(-fsanitize=address,undefined -fno-omit-frame-pointer)
  add_link_options(-fsanitize=address,undefined)
endif()

add_library(heif_guard STATIC
  src/heif_guard.cpp
  src/analyzer.cpp
  src/box_tree.cpp
)

target_include_directories(heif_guard
  PUBLIC
    $<BUILD_INTERFACE:${CMAKE_CURRENT_SOURCE_DIR}/include>
  PRIVATE
    ${CMAKE_CURRENT_SOURCE_DIR}/src
)

if(CMAKE_CXX_COMPILER_ID MATCHES "Clang|GNU")
  target_compile_options(heif_guard PRIVATE
    -Wall -Wextra -Wpedantic -Wshadow
  )
endif()

if(HEIF_GUARD_BUILD_TESTS)
  add_executable(heif_guard_tests
    tests/test_heif_guard.cpp
  )
  target_link_libraries(heif_guard_tests PRIVATE heif_guard)
  target_include_directories(heif_guard_tests PRIVATE
    ${CMAKE_CURRENT_SOURCE_DIR}/tests
  )
  if(CMAKE_CXX_COMPILER_ID MATCHES "Clang|GNU")
    target_compile_options(heif_guard_tests PRIVATE
      -Wall -Wextra -Wpedantic -Wshadow
    )
  endif()
  add_test(NAME heif_guard_unit_tests COMMAND heif_guard_tests)
endif()

if(HEIF_GUARD_BUILD_TOOLS)
  add_executable(heif_guard_cli
    tools/heif_guard_cli.cpp
  )
  set_target_properties(heif_guard_cli PROPERTIES OUTPUT_NAME heif-guard)
  target_link_libraries(heif_guard_cli PRIVATE heif_guard)
  if(CMAKE_CXX_COMPILER_ID MATCHES "Clang|GNU")
    target_compile_options(heif_guard_cli PRIVATE -Wall -Wextra -Wpedantic)
  endif()

  add_executable(heif_guard_make_fixtures
    tools/make_fixtures.cpp
  )
  target_include_directories(heif_guard_make_fixtures PRIVATE
    ${CMAKE_CURRENT_SOURCE_DIR}/tests
  )
  target_link_libraries(heif_guard_make_fixtures PRIVATE heif_guard)
  if(CMAKE_CXX_COMPILER_ID MATCHES "Clang|GNU")
    target_compile_options(heif_guard_make_fixtures PRIVATE -Wall -Wextra -Wpedantic)
  endif()

  if(HEIF_GUARD_BUILD_TESTS)
    add_test(
      NAME cli_fixture_check
      COMMAND /bin/sh
              ${CMAKE_CURRENT_SOURCE_DIR}/tests/cli_fixture_check.sh
              $<TARGET_FILE:heif_guard_cli>
              $<TARGET_FILE:heif_guard_make_fixtures>
              ${CMAKE_BINARY_DIR}/fixtures
    )
  endif()
endif()
