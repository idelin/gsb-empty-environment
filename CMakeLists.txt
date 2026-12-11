cmake_minimum_required(VERSION 3.16)

# Some minimal macOS sandboxes expose /usr/bin/ar as an xcode-select shim while
# the real Command Line Tools archive tool is present. Prefer the concrete
# tool in that layout unless the caller explicitly configured CMAKE_AR.
if(APPLE AND NOT CMAKE_AR AND EXISTS "/Library/Developer/CommandLineTools/usr/bin/ar")
  set(CMAKE_AR "/Library/Developer/CommandLineTools/usr/bin/ar" CACHE FILEPATH
      "Static archive tool" FORCE)
  set(CMAKE_RANLIB "/Library/Developer/CommandLineTools/usr/bin/ranlib" CACHE FILEPATH
      "Static archive index tool" FORCE)
endif()

project(hessian2_stream VERSION 1.0.0 LANGUAGES CXX)

set(CMAKE_CXX_STANDARD 20)
set(CMAKE_CXX_STANDARD_REQUIRED ON)
set(CMAKE_CXX_EXTENSIONS OFF)

if(NOT CMAKE_BUILD_TYPE AND NOT CMAKE_CONFIGURATION_TYPES)
  set(CMAKE_BUILD_TYPE Release CACHE STRING "Build type" FORCE)
endif()

option(HESSIAN2_BUILD_TESTS "Build Hessian 2.0 parser tests" ON)
option(HESSIAN2_BUILD_TOOLS "Build benchmark and dump tools" ON)

add_library(hessian2_stream src/stream.cpp)
target_include_directories(hessian2_stream PUBLIC
    "$<BUILD_INTERFACE:${CMAKE_CURRENT_SOURCE_DIR}/include>"
    "$<INSTALL_INTERFACE:${CMAKE_INSTALL_INCLUDEDIR}>")
target_compile_features(hessian2_stream PUBLIC cxx_std_20)

if(CMAKE_CXX_COMPILER_ID MATCHES "Clang|GNU")
  target_compile_options(hessian2_stream PRIVATE -Wall -Wextra -Wpedantic -Wshadow)
endif()

include(GNUInstallDirs)
install(TARGETS hessian2_stream
        ARCHIVE DESTINATION ${CMAKE_INSTALL_LIBDIR}
        LIBRARY DESTINATION ${CMAKE_INSTALL_LIBDIR}
        RUNTIME DESTINATION ${CMAKE_INSTALL_BINDIR})
install(DIRECTORY include/hessian2 DESTINATION ${CMAKE_INSTALL_INCLUDEDIR})

if(HESSIAN2_BUILD_TESTS)
  enable_testing()
  add_executable(hessian2_tests tests/test_stream.cpp)
  target_link_libraries(hessian2_tests PRIVATE hessian2_stream)
  if(CMAKE_CXX_COMPILER_ID MATCHES "Clang|GNU")
    target_compile_options(hessian2_tests PRIVATE -Wall -Wextra -Wpedantic -Wshadow)
  endif()
  add_test(NAME hessian2_tests COMMAND hessian2_tests)

  add_executable(hessian2_fuzz tests/fuzz_random.cpp)
  target_link_libraries(hessian2_fuzz PRIVATE hessian2_stream)
  if(CMAKE_CXX_COMPILER_ID MATCHES "Clang|GNU")
    target_compile_options(hessian2_fuzz PRIVATE -Wall -Wextra -Wpedantic -Wshadow)
  endif()
  add_test(NAME hessian2_fuzz COMMAND hessian2_fuzz)
endif()

if(HESSIAN2_BUILD_TOOLS)
  add_executable(hessian_bench bench/bench_stream.cpp)
  target_link_libraries(hessian_bench PRIVATE hessian2_stream)
  if(CMAKE_CXX_COMPILER_ID MATCHES "Clang|GNU")
    target_compile_options(hessian_bench PRIVATE -Wall -Wextra -Wpedantic -Wshadow)
  endif()

  add_executable(hessian_dump tools/hessian_dump.cpp)
  target_link_libraries(hessian_dump PRIVATE hessian2_stream)
  if(CMAKE_CXX_COMPILER_ID MATCHES "Clang|GNU")
    target_compile_options(hessian_dump PRIVATE -Wall -Wextra -Wpedantic -Wshadow)
  endif()
endif()
