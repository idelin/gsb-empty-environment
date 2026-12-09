cmake_minimum_required(VERSION 3.16)
# Some minimal macOS shells expose /usr/bin/ar as an xcode-select shim even
# when the standalone Command Line Tools are installed. Prefer the tool's
# real archiver when CMake has not explicitly selected one.
if(APPLE AND NOT CMAKE_AR)
  find_program(GSB_REAL_AR NAMES ar
    PATHS /Library/Developer/CommandLineTools/usr/bin
    NO_DEFAULT_PATH)
  if(GSB_REAL_AR)
    set(CMAKE_AR "${GSB_REAL_AR}" CACHE FILEPATH "Archiver" FORCE)
    find_program(GSB_REAL_RANLIB NAMES ranlib
      PATHS /Library/Developer/CommandLineTools/usr/bin
      NO_DEFAULT_PATH)
    if(GSB_REAL_RANLIB)
      set(CMAKE_RANLIB "${GSB_REAL_RANLIB}" CACHE FILEPATH "Ranlib" FORCE)
    endif()
  endif()
endif()

project(w10b4_be2431a6f3 CXX)
set(CMAKE_CXX_STANDARD 17)
set(CMAKE_CXX_STANDARD_REQUIRED ON)
set(CMAKE_CXX_EXTENSIONS OFF)

if(NOT CMAKE_BUILD_TYPE AND NOT CMAKE_CONFIGURATION_TYPES)
  set(CMAKE_BUILD_TYPE Release CACHE STRING "Build type" FORCE)
endif()

add_library(gsb_obb STATIC
  src/min_volume_obb.cpp
)
target_include_directories(gsb_obb PUBLIC
  ${CMAKE_CURRENT_SOURCE_DIR}/include
)
target_compile_options(gsb_obb PRIVATE
  -Wall -Wextra -Wpedantic
)

option(GSB_BUILD_TESTS "Build OBB unit tests" ON)
option(GSB_BUILD_BENCHMARK "Build OBB batch benchmark" ON)

if(GSB_BUILD_TESTS)
  enable_testing()
  add_executable(test_obb tests/test_obb.cpp)
  target_link_libraries(test_obb PRIVATE gsb_obb)
  target_compile_options(test_obb PRIVATE -Wall -Wextra -Wpedantic)
  add_test(NAME obb_unit_tests COMMAND test_obb)
endif()

if(GSB_BUILD_BENCHMARK)
  add_executable(bench_obb benchmarks/bench_obb.cpp)
  target_link_libraries(bench_obb PRIVATE gsb_obb)
  target_compile_options(bench_obb PRIVATE -Wall -Wextra -Wpedantic -O3)
endif()

include(GNUInstallDirs)
install(TARGETS gsb_obb
  ARCHIVE DESTINATION ${CMAKE_INSTALL_LIBDIR}
  LIBRARY DESTINATION ${CMAKE_INSTALL_LIBDIR}
  RUNTIME DESTINATION ${CMAKE_INSTALL_BINDIR})
install(DIRECTORY include/gsb DESTINATION ${CMAKE_INSTALL_INCLUDEDIR})
