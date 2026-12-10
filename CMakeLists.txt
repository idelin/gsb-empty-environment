cmake_minimum_required(VERSION 3.16)
project(w11_ff1bbf0666 CXX)

set(CMAKE_CXX_STANDARD 20)
set(CMAKE_CXX_STANDARD_REQUIRED ON)
set(CMAKE_CXX_EXTENSIONS OFF)

if(NOT CMAKE_BUILD_TYPE AND NOT CMAKE_CONFIGURATION_TYPES)
  set(CMAKE_BUILD_TYPE Release CACHE STRING "Build type" FORCE)
endif()

option(GSB_BUILD_TESTS "Build unit tests, fuzz-equivalence and stress binaries" ON)
option(GSB_BUILD_BENCH "Build throughput benchmark" ON)
option(GSB_SANITIZE "Build with AddressSanitizer + UndefinedBehaviorSanitizer" OFF)

add_library(gsb_stream_unpacker INTERFACE)
add_library(gsb::stream_unpacker ALIAS gsb_stream_unpacker)
target_include_directories(gsb_stream_unpacker INTERFACE
  $<BUILD_INTERFACE:${CMAKE_CURRENT_SOURCE_DIR}/include>)
target_compile_features(gsb_stream_unpacker INTERFACE cxx_std_20)

if(CMAKE_CXX_COMPILER_ID MATCHES "Clang|GNU")
  function(gsb_apply_warnings target)
    target_compile_options(${target} PRIVATE -Wall -Wextra -Wpedantic -Wshadow)
  endfunction()
else()
  function(gsb_apply_warnings target)
  endfunction()
endif()

add_executable(stream_unpack_cli tools/unpack_cli.cpp)
target_link_libraries(stream_unpack_cli PRIVATE gsb_stream_unpacker)
gsb_apply_warnings(stream_unpack_cli)

if(GSB_SANITIZE AND CMAKE_CXX_COMPILER_ID MATCHES "Clang|GNU")
  set(GSB_SANITIZE_FLAGS -fsanitize=address,undefined -fno-omit-frame-pointer -fno-sanitize-recover=all)
  add_compile_options(${GSB_SANITIZE_FLAGS})
  add_link_options(${GSB_SANITIZE_FLAGS})
endif()

if(GSB_BUILD_TESTS)
  enable_testing()

  add_executable(test_stream_unpacker tests/test_stream_unpacker.cpp)
  target_link_libraries(test_stream_unpacker PRIVATE gsb_stream_unpacker)
  gsb_apply_warnings(test_stream_unpacker)
  add_test(NAME stream_unpacker_unit COMMAND test_stream_unpacker)

  add_executable(memory_stress tests/memory_stress.cpp)
  target_link_libraries(memory_stress PRIVATE gsb_stream_unpacker)
  gsb_apply_warnings(memory_stress)
  add_test(NAME memory_stress_quick COMMAND memory_stress --bytes 33554432)
endif()

if(GSB_BUILD_BENCH)
  add_executable(bench_throughput tests/bench_throughput.cpp)
  target_link_libraries(bench_throughput PRIVATE gsb_stream_unpacker)
  gsb_apply_warnings(bench_throughput)
endif()

include(GNUInstallDirs)
install(DIRECTORY include/ DESTINATION ${CMAKE_INSTALL_INCLUDEDIR})
install(TARGETS stream_unpack_cli RUNTIME DESTINATION ${CMAKE_INSTALL_BINDIR})
install(TARGETS gsb_stream_unpacker EXPORT gsbStreamUnpackerTargets)
install(EXPORT gsbStreamUnpackerTargets NAMESPACE gsb:: DESTINATION
        ${CMAKE_INSTALL_LIBDIR}/cmake/gsb-stream-unpacker)
