cmake_minimum_required(VERSION 3.16)
project(w11_0c21f20fd8 LANGUAGES CXX)

set(CMAKE_CXX_STANDARD 20)
set(CMAKE_CXX_STANDARD_REQUIRED ON)
set(CMAKE_CXX_EXTENSIONS OFF)

if(NOT CMAKE_BUILD_TYPE AND NOT CMAKE_CONFIGURATION_TYPES)
  set(CMAKE_BUILD_TYPE Release CACHE STRING "Build type" FORCE)
endif()

function(emst_configure_target target)
  if(CMAKE_CXX_COMPILER_ID MATCHES "Clang|GNU")
    target_compile_options(${target} PRIVATE -Wall -Wextra -Wpedantic)
  elseif(MSVC)
    target_compile_options(${target} PRIVATE /W4 /permissive-)
  endif()
  if(CMAKE_BUILD_TYPE STREQUAL "Release" AND CMAKE_CXX_COMPILER_ID MATCHES "Clang|GNU")
    target_compile_options(${target} PRIVATE -O3 -DNDEBUG)
  endif()
endfunction()

add_library(emst
  src/emst.cpp
)
add_library(emst::emst ALIAS emst)

target_include_directories(emst PUBLIC
  $<BUILD_INTERFACE:${CMAKE_CURRENT_SOURCE_DIR}/include>
  $<INSTALL_INTERFACE:include>
)
emst_configure_target(emst)

include(GNUInstallDirs)
install(TARGETS emst
  ARCHIVE DESTINATION ${CMAKE_INSTALL_LIBDIR}
  LIBRARY DESTINATION ${CMAKE_INSTALL_LIBDIR}
  RUNTIME DESTINATION ${CMAKE_INSTALL_BINDIR}
)
install(FILES include/emst/emst.hpp
  DESTINATION ${CMAKE_INSTALL_INCLUDEDIR}/emst
)

add_executable(emst_test tests/test_emst.cpp)
target_link_libraries(emst_test PRIVATE emst)
emst_configure_target(emst_test)

add_executable(emst_bench bench/bench_emst.cpp)
target_link_libraries(emst_bench PRIVATE emst)
emst_configure_target(emst_bench)

add_executable(emst_grid_baseline bench/grid_baseline.cpp)
target_link_libraries(emst_grid_baseline PRIVATE emst)
emst_configure_target(emst_grid_baseline)

add_executable(emst_cli tools/emst_cli.cpp)
target_link_libraries(emst_cli PRIVATE emst)
emst_configure_target(emst_cli)

enable_testing()
add_test(NAME emst_unit COMMAND emst_test)
