cmake_minimum_required(VERSION 3.16)
project(musig2_core VERSION 0.1.0 LANGUAGES CXX)

# On macOS the /usr/bin/ar and /usr/bin/ranlib shims require an active
# xcode-select installation.  Prefer the standalone CommandLineTools copies
# when they are present so CMake can archive in headless environments.
if(APPLE AND EXISTS "/Library/Developer/CommandLineTools/usr/bin/ar")
  set(CMAKE_AR "/Library/Developer/CommandLineTools/usr/bin/ar"
      CACHE FILEPATH "Archiver" FORCE)
  set(CMAKE_RANLIB "/Library/Developer/CommandLineTools/usr/bin/ranlib"
      CACHE FILEPATH "Ranlib" FORCE)
endif()

set(CMAKE_CXX_STANDARD 17)
set(CMAKE_CXX_STANDARD_REQUIRED ON)
set(CMAKE_CXX_EXTENSIONS OFF)

add_library(musig2 STATIC
  src/musig2.cpp
  src/scalar.cpp
)

target_include_directories(musig2
  PUBLIC
    ${CMAKE_CURRENT_SOURCE_DIR}/include
  PRIVATE
    ${CMAKE_CURRENT_SOURCE_DIR}/src
)

target_compile_features(musig2 PUBLIC cxx_std_17)

if(CMAKE_CXX_COMPILER_ID MATCHES "Clang|GNU")
  target_compile_options(musig2 PRIVATE -Wall -Wextra -Wpedantic)
endif()

option(MUSIG2_BUILD_TESTS "Build the self-contained MuSig2 test suite" ON)

if(MUSIG2_BUILD_TESTS)
  enable_testing()

  add_executable(musig2_tests
    tests/test_musig2.cpp
    tests/test_backend.cpp
  )

  target_include_directories(musig2_tests PRIVATE
    ${CMAKE_CURRENT_SOURCE_DIR}/src
  )

  target_link_libraries(musig2_tests PRIVATE musig2)

  if(CMAKE_CXX_COMPILER_ID MATCHES "Clang|GNU")
    target_compile_options(musig2_tests PRIVATE -Wall -Wextra -Wpedantic)
  endif()

  add_test(NAME musig2_tests COMMAND musig2_tests)
endif()
