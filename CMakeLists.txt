cmake_minimum_required(VERSION 3.16)
project(w11_b9059411f5 LANGUAGES CXX)

set(CMAKE_CXX_STANDARD 20)
set(CMAKE_CXX_STANDARD_REQUIRED ON)
set(CMAKE_CXX_EXTENSIONS OFF)

option(ZSTD_STREAM_BUILD_TESTS "Build the stream-decoder test suite" ON)
option(ZSTD_STREAM_BUILD_TOOLS "Build command-line tools" ON)
option(ZSTD_STREAM_ENABLE_SANITIZERS "Enable ASan/UBSan for local hardening runs" OFF)

add_library(zstd_stream_decoder STATIC
  src/zstd_stream_decoder.cpp
  src/zstd_block_size_analyzer.cpp
)
target_include_directories(zstd_stream_decoder PUBLIC include)
target_compile_features(zstd_stream_decoder PUBLIC cxx_std_20)

if(MSVC)
  target_compile_options(zstd_stream_decoder PRIVATE /W4 /permissive-)
else()
  target_compile_options(zstd_stream_decoder PRIVATE -Wall -Wextra -Wpedantic
                         -Wconversion -Wsign-conversion)
endif()

if(ZSTD_STREAM_ENABLE_SANITIZERS AND NOT MSVC)
  target_compile_options(zstd_stream_decoder PUBLIC -fsanitize=address,undefined
                         -fno-omit-frame-pointer)
  target_link_options(zstd_stream_decoder PUBLIC -fsanitize=address,undefined)
endif()

if(ZSTD_STREAM_BUILD_TOOLS)
  add_executable(zstd-frame-scan tools/zstd_frame_scan.cpp)
  target_link_libraries(zstd-frame-scan PRIVATE zstd_stream_decoder)
endif()

if(ZSTD_STREAM_BUILD_TESTS)
  enable_testing()
  add_executable(zstd-stream-tests tests/zstd_stream_tests.cpp)
  target_link_libraries(zstd-stream-tests PRIVATE zstd_stream_decoder)
  if(NOT MSVC)
    target_compile_options(zstd-stream-tests PRIVATE -Wall -Wextra -Wpedantic
                           -Wconversion -Wsign-conversion)
  endif()
  add_test(NAME zstd-stream-tests COMMAND zstd-stream-tests)
endif()
