cmake_minimum_required(VERSION 3.16)
project(w05_970c88f6cb CXX)
set(CMAKE_CXX_STANDARD 17)
set(CMAKE_CXX_STANDARD_REQUIRED ON)
set(CMAKE_CXX_EXTENSIONS OFF)

if(NOT CMAKE_BUILD_TYPE AND NOT CMAKE_CONFIGURATION_TYPES)
  set(CMAKE_BUILD_TYPE Release CACHE STRING "Build type" FORCE)
endif()

# On some macOS harness images /usr/bin/ar is an xcode-select shim that fails
# when no Xcode is active, while the Command Line Tools ship a working ar.
# Prefer the CLT archiver/ranlib when present so the static library links.
if(APPLE)
  set(_ERP_CLT_AR "/Library/Developer/CommandLineTools/usr/bin/ar")
  set(_ERP_CLT_RANLIB "/Library/Developer/CommandLineTools/usr/bin/ranlib")
  if(EXISTS "${_ERP_CLT_AR}")
    set(CMAKE_AR "${_ERP_CLT_AR}" CACHE FILEPATH "Archiver" FORCE)
  endif()
  if(EXISTS "${_ERP_CLT_RANLIB}")
    set(CMAKE_RANLIB "${_ERP_CLT_RANLIB}" CACHE FILEPATH "Ranlib" FORCE)
  endif()
endif()

# Zero third-party dependency EAP-ERP (RFC 6696) server engine.
add_library(erp6696 STATIC
  src/sha256.cpp
  src/kdf.cpp
  src/wire.cpp
  src/engine.cpp
)
add_library(erp6696::erp6696 ALIAS erp6696)
target_include_directories(erp6696 PUBLIC
  $<BUILD_INTERFACE:${CMAKE_CURRENT_SOURCE_DIR}/include>
)
target_compile_options(erp6696 PRIVATE
  -Wall -Wextra -Wpedantic -Wshadow -Wconversion
)

# Complete unit test suite (custom minimal harness, no external frameworks).
add_executable(erp_tests tests/erp_tests.cpp)
target_link_libraries(erp_tests PRIVATE erp6696)
target_compile_options(erp_tests PRIVATE
  -Wall -Wextra -Wpedantic -Wshadow -Wconversion
)

enable_testing()
add_test(NAME erp_unit_tests COMMAND erp_tests)

# Small end-to-end demonstration of a normal fast re-authentication.
add_executable(erp_demo examples/end_to_end.cpp)
target_link_libraries(erp_demo PRIVATE erp6696)
target_compile_options(erp_demo PRIVATE
  -Wall -Wextra -Wpedantic -Wshadow -Wconversion
)
