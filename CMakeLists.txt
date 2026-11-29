cmake_minimum_required(VERSION 3.16)
project(audit_guard CXX)

set(CMAKE_CXX_STANDARD 17)
set(CMAKE_CXX_STANDARD_REQUIRED ON)
set(CMAKE_CXX_EXTENSIONS OFF)

option(AUDIT_GUARD_BUILD_TESTS "Build audit_guard unit tests" ON)

add_library(audit_guard STATIC
  src/wire_parser.cpp
  src/semantic_checks.cpp
  src/policy_analyzer.cpp
  src/validator.cpp
)

target_include_directories(audit_guard
  PUBLIC
    ${CMAKE_CURRENT_SOURCE_DIR}/include
  PRIVATE
    ${CMAKE_CURRENT_SOURCE_DIR}/src
)

target_compile_options(audit_guard PRIVATE
  -Wall
  -Wextra
  -Wconversion
  -Wsign-conversion
  -Werror
)

if(AUDIT_GUARD_BUILD_TESTS)
  enable_testing()
  add_subdirectory(tests)
endif()
