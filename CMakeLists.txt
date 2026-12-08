cmake_minimum_required(VERSION 3.16)
project(gsb_streaming_lexer CXX)

set(CMAKE_CXX_STANDARD 20)
set(CMAKE_CXX_STANDARD_REQUIRED ON)
set(CMAKE_CXX_EXTENSIONS OFF)

add_library(gsb_stream_lexer INTERFACE)
target_include_directories(gsb_stream_lexer INTERFACE
    "${CMAKE_CURRENT_SOURCE_DIR}/include")

add_executable(gsb_lex_cli tools/gsb_lex_cli.cpp)
target_link_libraries(gsb_lex_cli PRIVATE gsb_stream_lexer)
target_compile_options(gsb_lex_cli PRIVATE -Wall -Wextra -Wpedantic)

add_executable(test_streaming_lexer tests/test_streaming_lexer.cpp)
target_link_libraries(test_streaming_lexer PRIVATE gsb_stream_lexer)
target_compile_options(test_streaming_lexer PRIVATE -Wall -Wextra -Wpedantic)

enable_testing()
add_test(NAME streaming_lexer_equivalence COMMAND test_streaming_lexer)
