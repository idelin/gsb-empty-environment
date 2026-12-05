cmake_minimum_required(VERSION 3.16)
project(w06_2d1219cd38 CXX)

# On macOS with only the Command Line Tools installed, /usr/bin/ar and
# /usr/bin/ranlib are xcode-select shims that fail when no Xcode.app exists.
# Prefer the real archiver shipped inside the Command Line Tools.
if(APPLE AND EXISTS "/Library/Developer/CommandLineTools/usr/bin/ar")
  set(CMAKE_AR "/Library/Developer/CommandLineTools/usr/bin/ar"
      CACHE FILEPATH "Static archiver" FORCE)
  if(EXISTS "/Library/Developer/CommandLineTools/usr/bin/ranlib")
    set(CMAKE_RANLIB "/Library/Developer/CommandLineTools/usr/bin/ranlib"
        CACHE FILEPATH "Static archive indexer" FORCE)
  endif()
endif()

set(CMAKE_CXX_STANDARD 17)
set(CMAKE_CXX_STANDARD_REQUIRED ON)
set(CMAKE_CXX_EXTENSIONS OFF)

if(NOT CMAKE_BUILD_TYPE)
  set(CMAKE_BUILD_TYPE Release CACHE STRING "Build type" FORCE)
endif()

add_library(vmdk_audit STATIC
  src/reader.cpp
  src/descriptor.cpp
  src/audit.cpp
  src/report.cpp
)
target_include_directories(vmdk_audit PUBLIC
  ${CMAKE_CURRENT_SOURCE_DIR}/include
)
if(CMAKE_CXX_COMPILER_ID MATCHES "Clang|GNU|AppleClang")
  target_compile_options(vmdk_audit PRIVATE -Wall -Wextra -Wpedantic)
endif()

add_executable(vmdk_audit_cli tools/vmdk_audit_cli.cpp)
target_link_libraries(vmdk_audit_cli PRIVATE vmdk_audit)
if(CMAKE_CXX_COMPILER_ID MATCHES "Clang|GNU|AppleClang")
  target_compile_options(vmdk_audit_cli PRIVATE -Wall -Wextra -Wpedantic)
endif()

enable_testing()
add_executable(vmdk_tests tests/test_vmdk_audit.cpp)
target_link_libraries(vmdk_tests PRIVATE vmdk_audit)
target_include_directories(vmdk_tests PRIVATE ${CMAKE_CURRENT_SOURCE_DIR}/tests)
if(CMAKE_CXX_COMPILER_ID MATCHES "Clang|GNU|AppleClang")
  target_compile_options(vmdk_tests PRIVATE -Wall -Wextra -Wpedantic)
endif()
add_test(NAME vmdk_unit_tests COMMAND vmdk_tests)
