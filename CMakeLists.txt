cmake_minimum_required(VERSION 3.16)

# In some minimal macOS sandboxes the /usr/bin/ar and /usr/bin/ranlib shims
# cannot resolve an active developer directory (xcode-select fails).  Prefer
# the real Command Line Tools archive tools when present; a user-provided
# -DCMAKE_AR/-DCMAKE_RANLIB always wins.  Must run before project() so the
# compiler/binutils detection picks the override.  On other platforms no-op.
if(APPLE AND NOT CMAKE_AR)
  if(EXISTS "/Library/Developer/CommandLineTools/usr/bin/ar")
    set(CMAKE_AR "/Library/Developer/CommandLineTools/usr/bin/ar"
        CACHE FILEPATH "Static archive tool" FORCE)
    if(EXISTS "/Library/Developer/CommandLineTools/usr/bin/ranlib")
      set(CMAKE_RANLIB "/Library/Developer/CommandLineTools/usr/bin/ranlib"
          CACHE FILEPATH "Static archive indexer" FORCE)
    endif()
  endif()
endif()

project(w08_52cd8e4373 CXX)

set(CMAKE_CXX_STANDARD 17)
set(CMAKE_CXX_STANDARD_REQUIRED ON)
set(CMAKE_CXX_EXTENSIONS OFF)

if(NOT CMAKE_BUILD_TYPE AND NOT CMAKE_CONFIGURATION_TYPES)
  set(CMAKE_BUILD_TYPE "Release" CACHE STRING "Build type" FORCE)
endif()

set(PEF_WARNING_FLAGS -Wall -Wextra -Wpedantic -Wshadow -Wconversion)

add_library(pef_security STATIC
  src/pef_scan.cpp
  src/pef_pidata.cpp
  src/pef_reloc.cpp
)
target_include_directories(pef_security PUBLIC
  ${CMAKE_CURRENT_SOURCE_DIR}/include
)
target_compile_options(pef_security PRIVATE ${PEF_WARNING_FLAGS})

add_executable(pefcheck tools/pefcheck.cpp)
target_link_libraries(pefcheck PRIVATE pef_security)
target_compile_options(pefcheck PRIVATE ${PEF_WARNING_FLAGS})

enable_testing()

add_executable(pef_tests tests/test_pef.cpp)
target_link_libraries(pef_tests PRIVATE pef_security)
target_compile_options(pef_tests PRIVATE ${PEF_WARNING_FLAGS})

add_test(NAME pef_unit_tests COMMAND pef_tests)
add_test(NAME pefcli_help COMMAND pefcheck --help)
