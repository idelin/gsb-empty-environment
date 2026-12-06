cmake_minimum_required(VERSION 3.16)
project(w07_ed2a86c66f CXX)
set(CMAKE_CXX_STANDARD 17)
set(CMAKE_CXX_STANDARD_REQUIRED ON)

# Some macOS/CI environments ship /usr/bin/ar and /usr/bin/ranlib as
# xcode-select shims that fail when no active developer directory is set, even
# though the Command Line Tools binaries are present directly. Fall back to the
# CLT archiver in that case so the build does not depend on xcode-select.
if(APPLE)
  execute_process(
    COMMAND xcode-select -p
    OUTPUT_VARIABLE GSB_XCODE_DEVELOPER_DIR
    ERROR_QUIET
    RESULT_VARIABLE GSB_XCODE_SELECT_RC)
  if(NOT GSB_XCODE_SELECT_RC EQUAL 0 AND
     EXISTS "/Library/Developer/CommandLineTools/usr/bin/ar")
    set(CMAKE_AR "/Library/Developer/CommandLineTools/usr/bin/ar"
        CACHE FILEPATH "Static library archiver" FORCE)
    set(CMAKE_RANLIB "/Library/Developer/CommandLineTools/usr/bin/ranlib"
        CACHE FILEPATH "Static library ranlib" FORCE)
    message(STATUS "Using Command Line Tools ar/ranlib: ${CMAKE_AR}")
  endif()
endif()

if(NOT CMAKE_BUILD_TYPE AND NOT CMAKE_CONFIGURATION_TYPES)
  set(CMAKE_BUILD_TYPE Release CACHE STRING "Build type" FORCE)
endif()

set(GSB_AUTH_SOURCES
  src/bytes.cpp
  src/error.cpp
  src/sha256.cpp
  src/aes128.cpp
  src/gcm.cpp
  src/rng_clock.cpp
  src/kdf.cpp
  src/frames.cpp
  src/replay_cache.cpp
  src/auth_state.cpp
)

add_library(gsb_auth STATIC ${GSB_AUTH_SOURCES})
target_include_directories(gsb_auth PUBLIC
  $<BUILD_INTERFACE:${CMAKE_CURRENT_SOURCE_DIR}/include>
)
if(CMAKE_CXX_COMPILER_ID MATCHES "Clang|GNU")
  target_compile_options(gsb_auth PRIVATE -Wall -Wextra -Wpedantic -Wshadow)
endif()

enable_testing()

function(gsb_add_test name source)
  add_executable(${name} ${source})
  target_link_libraries(${name} PRIVATE gsb_auth)
  if(CMAKE_CXX_COMPILER_ID MATCHES "Clang|GNU")
    target_compile_options(${name} PRIVATE -Wall -Wextra -Wpedantic -Wshadow)
  endif()
  add_test(NAME ${name} COMMAND ${name})
endfunction()

gsb_add_test(test_crypto tests/test_crypto.cpp)
gsb_add_test(test_frames tests/test_frames.cpp)
gsb_add_test(test_auth tests/test_auth.cpp)

option(GSB_BUILD_EXAMPLES "Build the in-process handshake demo" ON)
if(GSB_BUILD_EXAMPLES)
  add_executable(gsb_demo examples/handshake_demo.cpp)
  target_link_libraries(gsb_demo PRIVATE gsb_auth)
  if(CMAKE_CXX_COMPILER_ID MATCHES "Clang|GNU")
    target_compile_options(gsb_demo PRIVATE -Wall -Wextra -Wpedantic)
  endif()
  add_test(NAME demo_handshake COMMAND gsb_demo)
endif()
