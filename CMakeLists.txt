cmake_minimum_required(VERSION 3.16)

if(APPLE)
  set(GSB_COMMAND_LINE_TOOLS /Library/Developer/CommandLineTools/usr/bin)
  if(EXISTS "${GSB_COMMAND_LINE_TOOLS}/ar")
    set(CMAKE_AR "${GSB_COMMAND_LINE_TOOLS}/ar" CACHE FILEPATH "Archiver" FORCE)
    set(CMAKE_RANLIB "${GSB_COMMAND_LINE_TOOLS}/ranlib" CACHE FILEPATH "Ranlib" FORCE)
  endif()
endif()

project(w10b4_9929309bc7 CXX)
set(CMAKE_CXX_STANDARD 17)
set(CMAKE_CXX_STANDARD_REQUIRED ON)
set(CMAKE_POSITION_INDEPENDENT_CODE ON)

option(GSB_BUILD_TESTS "Build GSB solver tests" ON)
option(GSB_BUILD_BENCHMARKS "Build GSB large benchmark" ON)

add_library(gsb_eigen STATIC
  src/error.cpp
  src/sparse.cpp
  src/certify.cpp
  src/dense_solver.cpp
  src/sparse_solver.cpp
  src/solver.cpp
)
target_include_directories(gsb_eigen PUBLIC
  ${CMAKE_CURRENT_SOURCE_DIR}/include
  PRIVATE
  ${CMAKE_CURRENT_SOURCE_DIR}/src
)
if(CMAKE_CXX_COMPILER_ID MATCHES "Clang|GNU")
  target_compile_options(gsb_eigen PRIVATE -O3 -Wall -Wextra -Wno-unused-parameter
    -Wno-deprecated-declarations)
endif()
if(APPLE)
  target_link_libraries(gsb_eigen PUBLIC "-framework Accelerate")
endif()

include(GNUInstallDirs)
install(TARGETS gsb_eigen
  ARCHIVE DESTINATION "${CMAKE_INSTALL_LIBDIR}")
install(DIRECTORY include/gsb
  DESTINATION "${CMAKE_INSTALL_INCLUDEDIR}")

if(GSB_BUILD_TESTS)
  enable_testing()
  add_executable(gsb_tests tests/test_eigensolver.cpp)
  target_link_libraries(gsb_tests PRIVATE gsb_eigen)
  if(CMAKE_CXX_COMPILER_ID MATCHES "Clang|GNU")
    target_compile_options(gsb_tests PRIVATE -O2 -Wall -Wextra -Wno-unused-parameter)
  endif()
  add_test(NAME gsb_unit_tests COMMAND gsb_tests)
endif()

if(GSB_BUILD_BENCHMARKS)
  add_executable(gsb_benchmark tests/benchmark_large.cpp)
  target_link_libraries(gsb_benchmark PRIVATE gsb_eigen)
  if(CMAKE_CXX_COMPILER_ID MATCHES "Clang|GNU")
    target_compile_options(gsb_benchmark PRIVATE -O3 -Wall -Wextra -Wno-unused-parameter)
  endif()
endif()
