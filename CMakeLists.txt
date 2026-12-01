cmake_minimum_required(VERSION 3.16)
project(tdx_memory_audit LANGUAGES CXX)

set(CMAKE_CXX_STANDARD 17)
set(CMAKE_CXX_STANDARD_REQUIRED ON)
set(CMAKE_CXX_EXTENSIONS OFF)

if(APPLE)
  get_filename_component(tdx_cxx_compiler_real "${CMAKE_CXX_COMPILER}" REALPATH)
  get_filename_component(tdx_toolchain_bin "${tdx_cxx_compiler_real}" DIRECTORY)
  if(EXISTS "${tdx_toolchain_bin}/ar")
    set(CMAKE_AR "${tdx_toolchain_bin}/ar" CACHE FILEPATH "Static archive tool" FORCE)
  endif()
  if(EXISTS "${tdx_toolchain_bin}/ranlib")
    set(CMAKE_RANLIB "${tdx_toolchain_bin}/ranlib" CACHE FILEPATH "Static library index tool" FORCE)
  endif()
endif()

add_library(tdx_audit STATIC
  src/tdx_memory_audit.cpp
)

target_include_directories(tdx_audit PUBLIC
  "${CMAKE_CURRENT_SOURCE_DIR}/include"
)

target_compile_options(tdx_audit PRIVATE
  -Wall
  -Wextra
  -Wconversion
  -Werror
)

add_executable(tdx_audit_tests
  tests/test_tdx_audit.cpp
)

target_link_libraries(tdx_audit_tests PRIVATE tdx_audit)

target_compile_options(tdx_audit_tests PRIVATE
  -Wall
  -Wextra
  -Wconversion
  -Werror
)

enable_testing()
add_test(NAME tdx_memory_audit_unit COMMAND tdx_audit_tests)
