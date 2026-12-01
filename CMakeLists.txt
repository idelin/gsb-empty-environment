cmake_minimum_required(VERSION 3.16)

if(APPLE)
  find_program(PG_GUARD_CLANG_TOOL_AR NAMES ar
      HINTS /Library/Developer/CommandLineTools/usr/bin
      NO_DEFAULT_PATH)
  if(PG_GUARD_CLANG_TOOL_AR)
    set(CMAKE_AR "${PG_GUARD_CLANG_TOOL_AR}" CACHE FILEPATH "Archiver for pg_guard" FORCE)
  endif()
  find_program(PG_GUARD_CLANG_TOOL_RANLIB NAMES ranlib
      HINTS /Library/Developer/CommandLineTools/usr/bin
      NO_DEFAULT_PATH)
  if(PG_GUARD_CLANG_TOOL_RANLIB)
    set(CMAKE_RANLIB "${PG_GUARD_CLANG_TOOL_RANLIB}" CACHE FILEPATH "Ranlib for pg_guard" FORCE)
  endif()
endif()

project(pg_guard LANGUAGES CXX)
set(CMAKE_CXX_STANDARD 17)
set(CMAKE_CXX_STANDARD_REQUIRED ON)
set(CMAKE_CXX_EXTENSIONS OFF)

add_library(pg_guard STATIC
    src/pg_guard.cpp
)
target_include_directories(pg_guard PUBLIC
    ${CMAKE_CURRENT_SOURCE_DIR}/include
)
target_compile_options(pg_guard PRIVATE
    -Wall
    -Wextra
    -Wconversion
    -Werror
)

enable_testing()

add_executable(pg_guard_tests
    tests/test_pg_guard.cpp
)
target_link_libraries(pg_guard_tests PRIVATE pg_guard)
target_compile_options(pg_guard_tests PRIVATE
    -Wall
    -Wextra
    -Wconversion
    -Werror
)

add_test(NAME pg_guard_tests COMMAND pg_guard_tests)
