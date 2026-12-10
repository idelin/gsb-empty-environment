cmake_minimum_required(VERSION 3.16)
# Some command-line sandboxes expose the real CommandLineTools binaries but
# /usr/bin/ar is an xcode-select shim that cannot request a developer dir.
if(APPLE AND NOT CMAKE_AR AND EXISTS "/Library/Developer/CommandLineTools/usr/bin/ar")
  set(CMAKE_AR "/Library/Developer/CommandLineTools/usr/bin/ar"
      CACHE FILEPATH "Static library archiver" FORCE)
  set(CMAKE_RANLIB "/Library/Developer/CommandLineTools/usr/bin/ranlib"
      CACHE FILEPATH "Static library indexer" FORCE)
endif()

project(w10b3_07aca9e9f7 CXX)

set(CMAKE_CXX_STANDARD 17)
set(CMAKE_CXX_STANDARD_REQUIRED ON)

if(NOT CMAKE_BUILD_TYPE AND NOT CMAKE_CONFIGURATION_TYPES)
  set(CMAKE_BUILD_TYPE Release CACHE STRING "Build type" FORCE)
endif()

add_library(gsb_visibility
  src/visibility.cpp
)
target_include_directories(gsb_visibility PUBLIC
  ${CMAKE_CURRENT_SOURCE_DIR}/include
)
target_compile_features(gsb_visibility PUBLIC cxx_std_17)

if(CMAKE_CXX_COMPILER_ID MATCHES "Clang|GNU")
  target_compile_options(gsb_visibility PRIVATE
    -Wall
    -Wextra
    -Wno-unused-parameter
    -Wno-unused-variable
  )
endif()

option(GSB_BUILD_TESTS "Build correctness tests" ON)
option(GSB_BUILD_BENCHMARKS "Build scale benchmark" ON)

if(GSB_BUILD_TESTS)
  enable_testing()
  add_executable(gsb_tests tests/test_visibility.cpp)
  target_link_libraries(gsb_tests PRIVATE gsb_visibility)
  if(CMAKE_CXX_COMPILER_ID MATCHES "Clang|GNU")
    target_compile_options(gsb_tests PRIVATE -Wall -Wextra)
  endif()
  add_test(NAME gsb_visibility_tests COMMAND gsb_tests)
endif()

if(GSB_BUILD_BENCHMARKS)
  add_executable(gsb_bench benchmarks/bench_scene.cpp)
  target_link_libraries(gsb_bench PRIVATE gsb_visibility)
  if(CMAKE_CXX_COMPILER_ID MATCHES "Clang|GNU")
    target_compile_options(gsb_bench PRIVATE -O3 -march=native -Wall -Wextra)
  endif()
endif()

include(GNUInstallDirs)
install(TARGETS gsb_visibility
  ARCHIVE DESTINATION ${CMAKE_INSTALL_LIBDIR}
  LIBRARY DESTINATION ${CMAKE_INSTALL_LIBDIR}
  RUNTIME DESTINATION ${CMAKE_INSTALL_BINDIR}
)
install(DIRECTORY include/gsb
  DESTINATION ${CMAKE_INSTALL_INCLUDEDIR}
)
