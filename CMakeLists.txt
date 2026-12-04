cmake_minimum_required(VERSION 3.16)
project(whart_gateway_security CXX)

set(CMAKE_CXX_STANDARD 17)
set(CMAKE_CXX_STANDARD_REQUIRED ON)
set(CMAKE_CXX_EXTENSIONS OFF)

# Some Xcode-less macOS toolchains expose /usr/bin/ar as a stub while the
# real archiver lives next to the compiler.  Prefer the compiler-reported
# archiver so a static library remains buildable in that environment.
if(CMAKE_CXX_COMPILER_AR AND CMAKE_CXX_COMPILER_RANLIB)
  set(WHART_AR "${CMAKE_CXX_COMPILER_AR}")
  set(WHART_RANLIB "${CMAKE_CXX_COMPILER_RANLIB}")
elseif(APPLE)
  find_program(WHART_AR NAMES ar llvm-ar
    PATHS
      "/Library/Developer/CommandLineTools/usr/bin"
      "/Applications/Xcode.app/Contents/Developer/Toolchains/XcodeDefault.xctoolchain/usr/bin"
    NO_DEFAULT_PATH)
  find_program(WHART_RANLIB NAMES ranlib llvm-ranlib
    PATHS
      "/Library/Developer/CommandLineTools/usr/bin"
      "/Applications/Xcode.app/Contents/Developer/Toolchains/XcodeDefault.xctoolchain/usr/bin"
    NO_DEFAULT_PATH)
endif()

if(WHART_AR AND WHART_RANLIB)
  set(CMAKE_CXX_ARCHIVE_CREATE
      "${WHART_AR} qc <TARGET> <LINK_FLAGS> <OBJECTS>")
  set(CMAKE_CXX_ARCHIVE_APPEND "${WHART_AR} q <TARGET> <OBJECTS>")
  set(CMAKE_CXX_ARCHIVE_FINISH "${WHART_RANLIB} <TARGET>")
endif()

add_library(whart
  src/types.cpp
  src/ccm.cpp
  src/frames.cpp
  src/analyzer.cpp
)
target_include_directories(whart PUBLIC ${CMAKE_CURRENT_SOURCE_DIR}/include)
target_compile_features(whart PUBLIC cxx_std_17)

if (MSVC)
  target_compile_options(whart PRIVATE /W4 /permissive-)
else()
  target_compile_options(whart PRIVATE -Wall -Wextra -Wpedantic)
endif()

enable_testing()

add_executable(whart_tests
  tests/test_main.cpp
  tests/test_framework.cpp
  tests/aes128_ref.cpp
  tests/test_aes.cpp
  tests/test_ccm.cpp
  tests/test_frames.cpp
  tests/test_analyzer.cpp
)
target_link_libraries(whart_tests PRIVATE whart)
target_include_directories(whart_tests PRIVATE ${CMAKE_CURRENT_SOURCE_DIR}/tests)
if (MSVC)
  target_compile_options(whart_tests PRIVATE /W4 /permissive-)
else()
  target_compile_options(whart_tests PRIVATE -Wall -Wextra -Wpedantic)
endif()

add_test(NAME whart.unit COMMAND whart_tests)
